set -eu
case $0 in */*) CDPATH= cd -P "${0%/*}/." ;; esac
./cove-linux --check
scratch=$(mktemp -d "$PWD/rootfs/work/case.XXXXXXXX")
cleanup() { rm -f "$scratch/source" "$scratch/result" && rmdir "$scratch"; }
trap cleanup 0
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
cwd=/work/${scratch##*/}
path_status=0
path_log=$(./path-check rootfs "$cwd" 2>&1) || path_status=$?
if [ "$path_status" -ne 0 ]; then
    printf '%s\n' "$path_log" >&2
    printf 'shell-test: path preflight failed (status %s)\n' "$path_status" >&2
    exit "$path_status"
fi
printf 'PATH PASS\n'
status=0
env -i PATH=/bin HOME=/work TMPDIR=/tmp LC_ALL=C ./cove-linux --root rootfs --bind /dev/null:/dev/null --cwd "$cwd" -- \
    /bin/sh /data/shell_case.sh /bin/busybox /bin/sh /data/message "$cwd" || status=$?
if [ "$status" != 37 ]; then
    printf 'shell-test: expected guest exit 37, got %s\n' "$status" >&2
    [ "$status" != 0 ] || exit 1
    exit "$status"
fi
[ ! -e "$scratch/source" ] || { echo 'shell-test: mv left its source' >&2; exit 1; }
actual=$(cat "$scratch/result" && printf .) || { echo 'shell-test: result file missing' >&2; exit 1; }
[ "$actual" = 'cove-shell-data
second line
.' ] || { echo 'shell-test: wrong result file' >&2; exit 1; }
trap - 0 HUP INT TERM
cleanup
printf 'SHELL PASS\n'
