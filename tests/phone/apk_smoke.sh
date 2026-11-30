#!/bin/sh
set -eu
case $0 in */*) CDPATH= cd -P "${0%/*}/." ;; esac
kit=$(pwd -P)
rootfs=$kit/alpine-rootfs
launcher=$kit/cove-linux
hook_dir=$rootfs/etc/apk/commit_hooks.d
hook=$hook_dir/cove-alpine-smoke
hook_log=$rootfs/var/lib/cove-apk-commit-hook.log
[ "$#" -le 1 ] || { echo 'usage: sh apk-smoke.sh [optional-resolv.conf]' >&2; exit 2; }
[ -x "$launcher" ] || { echo 'apk-smoke: missing Cove launcher; extract the whole kit in Termux $HOME' >&2; exit 1; }
[ ! -L "$rootfs" ] && [ -d "$rootfs" ] || { echo 'apk-smoke: rootfs is missing or symlinked; run sh setup.sh' >&2; exit 1; }
[ -x "$rootfs/sbin/apk" ] && [ -x "$rootfs/lib/ld-musl-aarch64.so.1" ] || {
    echo 'apk-smoke: Alpine rootfs is missing; run sh setup.sh first' >&2
    exit 1
}
[ -d "$rootfs/etc/apk" ] && [ ! -L "$rootfs/etc/apk" ] &&
[ -f "$rootfs/etc/apk/repositories" ] &&
[ -f "$rootfs/etc/apk/keys/alpine-devel@lists.alpinelinux.org-616ae350.rsa.pub" ] || {
    echo 'apk-smoke: Alpine repositories or official trust keys are missing' >&2
    exit 1
}
[ ! -e "$rootfs/usr/bin/jq" ] && [ ! -L "$rootfs/usr/bin/jq" ] || {
    echo 'apk-smoke: jq already exists; use a fresh rootfs so this proves a new install' >&2
    exit 1
}

if [ "$#" -gt 0 ]; then
    sh ./alpine-dns.sh "$rootfs" "$1"
else
    sh ./alpine-dns.sh "$rootfs"
fi
"$launcher" --check
printf 'Alpine rootfs: %s\n' "$rootfs"
printf 'Checking guest root identity (Android host identity is unchanged)...\n'
identity=$(env -i PATH=/bin:/usr/bin HOME=/root TMPDIR=/tmp LC_ALL=C \
    "$launcher" --root-id --root "$rootfs" --bind /dev/null:/dev/null --cwd / -- \
    /bin/busybox id) || { echo 'apk-smoke: could not start Alpine id in guest-root mode' >&2; exit 1; }
printf '%s\n' "$identity"
case $identity in *'uid=0(root)'*'gid=0(root)'*) ;; *) echo 'apk-smoke: guest identity is not root' >&2; exit 1 ;; esac
[ ! -e "$hook_dir" ] && [ ! -L "$hook_dir" ] || {
    echo 'apk-smoke: refusing to overwrite an existing apk commit hook directory' >&2
    exit 1
}
[ -d "$rootfs/var" ] && [ ! -L "$rootfs/var" ] &&
[ -d "$rootfs/var/lib" ] && [ ! -L "$rootfs/var/lib" ] || {
    echo 'apk-smoke: rootfs is missing a safe /var/lib for the hook result' >&2
    exit 1
}
[ ! -e "$hook_log" ] && [ ! -L "$hook_log" ] || {
    echo 'apk-smoke: hook result already exists; use a fresh rootfs' >&2
    exit 1
}
remove_hook() {
    rm -f "$hook" || { echo 'apk-smoke: could not remove the temporary apk commit hook' >&2; return 1; }
    rmdir "$hook_dir" || { echo 'apk-smoke: temporary apk commit hook directory is not empty' >&2; return 1; }
}
cleanup_hook() {
    status=$?
    trap - 0
    remove_hook || status=1
    exit "$status"
}
trap cleanup_hook 0
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir "$hook_dir"
cat > "$hook" <<'EOF'
#!/bin/sh
set -eu
case ${1-} in
    pre-commit)
        printf '%s\n' "$1" >> /var/lib/cove-apk-commit-hook.log
        probe=/var/lib/.cove-dac-probe
        printf 'guest root can read mode-000\n' > "$probe"
        chmod 000 "$probe"
        contents=
        IFS= read -r contents < "$probe" || { echo 'apk-smoke: guest root could not open a mode-000 file' >&2; exit 1; }
        [ "$contents" = 'guest root can read mode-000' ] || { echo 'apk-smoke: guest root read the wrong mode-000 contents' >&2; exit 1; }
        mode=$(stat -c '%a' "$probe") || { echo 'apk-smoke: could not read back the probe mode' >&2; exit 1; }
        [ "$mode" = 0 ] || { echo "apk-smoke: guest root access left mode $mode on a mode-000 file" >&2; exit 1; }
        chmod 600 "$probe"
        rm "$probe"
        printf 'dac-override=PASS\n' >> /var/lib/cove-apk-commit-hook.log
        ;;
    post-commit) printf '%s\n' "$1" >> /var/lib/cove-apk-commit-hook.log ;;
    *) exit 2 ;;
esac
EOF
chmod 755 "$hook"
printf 'Installing jq from the signed Alpine v3.24 repository (TLS verification on, normal scripts, commit hooks and ownership)...\n'
if apk_log=$(env -i PATH=/bin:/usr/bin HOME=/root TMPDIR=/tmp LC_ALL=C \
    "$launcher" --root-id --root "$rootfs" --bind /dev/null:/dev/null --cwd / -- \
    /sbin/apk --root / --no-cache --no-progress --no-interactive --timeout 45 \
    add jq 2>&1); then
    printf '%s\n' "$apk_log"
else
    status=$?
    printf '%s\n' "$apk_log" >&2
    printf 'apk-smoke: apk add failed with status %s; do not treat this as an install pass\n' "$status" >&2
    exit "$status"
fi

[ -f "$hook_log" ] && [ ! -L "$hook_log" ] || {
    echo 'apk-smoke: apk add succeeded but the commit hook result is missing' >&2
    exit 1
}
if ! awk '$0 == "pre-commit" { pre = 1 } $0 == "post-commit" { post = 1 }
    END { exit !(pre && post) }' "$hook_log"; then
    echo 'apk-smoke: apk commit hook did not run both expected stages' >&2
    exit 1
fi
if ! awk '$0 == "dac-override=PASS" { ok = 1 } END { exit !ok }' "$hook_log"; then
    echo 'apk-smoke: apk commit hook did not prove DAC override' >&2
    exit 1
fi
printf 'apk commit hook stages and DAC override check: pre-commit dac-override=PASS post-commit\n'
if apk_status=$(env -i PATH=/bin:/usr/bin HOME=/root TMPDIR=/tmp LC_ALL=C \
    "$launcher" --root-id --root "$rootfs" --bind /dev/null:/dev/null --cwd / -- \
    /sbin/apk --root / --no-cache info -e jq 2>&1); then
    [ "$apk_status" = jq ] || {
        printf 'apk-smoke: apk status returned unexpected output: %s\n' "$apk_status" >&2
        exit 1
    }
    printf 'apk installed status: %s\n' "$apk_status"
else
    status=$?
    printf '%s\n' "$apk_status" >&2
    printf 'apk-smoke: could not confirm jq in the apk database (status %s)\n' "$status" >&2
    exit "$status"
fi

[ -x "$rootfs/usr/bin/jq" ] || { echo 'apk-smoke: apk returned success but installed jq is missing' >&2; exit 1; }
result=$(printf '%s\n' '{"engine":"cove","values":[1,2,3]}' | \
    env -i PATH=/bin:/usr/bin HOME=/root TMPDIR=/tmp LC_ALL=C \
    "$launcher" --root-id --root "$rootfs" --bind /dev/null:/dev/null --cwd / -- \
    /usr/bin/jq -er '.engine + ":" + (.values | add | tostring)') || {
    echo 'apk-smoke: installed jq failed to execute' >&2
    exit 1
}
[ "$result" = 'cove:6' ] || {
    printf 'apk-smoke: jq returned unexpected output: %s\n' "$result" >&2
    exit 1
}
remove_hook
trap - 0 HUP INT TERM
printf 'installed Alpine jq output: %s\n' "$result"
printf 'ALPINE APK PASS\n'
