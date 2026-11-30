#!/bin/sh
set -eu
case $0 in */*) CDPATH= cd -P "${0%/*}/." ;; esac
kit=$(pwd -P)
rootfs=$kit/alpine-rootfs
url=$(cat alpine-rootfs.url)
expected=$(cat alpine-rootfs.sha256 | awk 'NR == 1 { print $1 }')
expected_size=$(cat alpine-rootfs.size | awk 'NR == 1 { print $1 }')

for utility in curl sha256sum tar mktemp; do
    command -v "$utility" >/dev/null 2>&1 || {
        echo "alpine-setup: missing $utility; in Termux run: pkg install curl coreutils tar" >&2
        exit 127
    }
done
case $url in https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/aarch64/alpine-minirootfs-3.24.4-aarch64.tar.gz) ;; *)
    echo 'alpine-setup: unexpected pinned rootfs URL' >&2; exit 2 ;;
esac
case $expected:$expected_size in 4b14c18f7e90a063b61462ea1462a5732c154bf6adad594974fe6487cd98a8de:4029843) ;; *)
    echo 'alpine-setup: unexpected pinned rootfs digest or size' >&2; exit 2 ;;
esac
if [ -e "$rootfs" ] || [ -L "$rootfs" ]; then
    echo "alpine-setup: refusing to overwrite existing $rootfs" >&2
    exit 1
fi

stage=$(mktemp -d "$kit/.alpine-setup.XXXXXXXX")
cleanup() { rm -rf "$stage"; }
trap cleanup 0
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
archive=$stage/alpine-minirootfs.tar.gz
printf 'Downloading pinned Alpine 3.24.4 aarch64 minirootfs...\n'
curl -q -fLsS --proto '=https' --proto-redir '=https' --connect-timeout 20 --max-time 180 -o "$archive" "$url"
actual_size=$(wc -c < "$archive" | tr -d '[:space:]')
[ "$actual_size" = "$expected_size" ] || { echo 'alpine-setup: rootfs archive size mismatch' >&2; exit 1; }
printf '%s  %s\n' "$expected" "$archive" | sha256sum -c -
mkdir "$stage/rootfs"
tar -xopf "$archive" -C "$stage/rootfs"
[ -x "$stage/rootfs/sbin/apk" ] &&
[ -x "$stage/rootfs/lib/ld-musl-aarch64.so.1" ] &&
[ -f "$stage/rootfs/etc/apk/keys/alpine-devel@lists.alpinelinux.org-616ae350.rsa.pub" ] || {
    echo 'alpine-setup: extracted Alpine rootfs is missing its package manager, loader, or trust keys' >&2
    exit 1
}
[ ! -e "$rootfs" ] && [ ! -L "$rootfs" ] || { echo 'alpine-setup: target appeared during extraction; refusing to overwrite it' >&2; exit 1; }
mv "$stage/rootfs" "$rootfs"
rm -f "$archive"
rmdir "$stage"
trap - 0 HUP INT TERM
printf 'Alpine 3.24.4 aarch64 rootfs ready: %s\n' "$rootfs"
printf 'Next: sh apk-smoke.sh [optional-resolv.conf]\n'
