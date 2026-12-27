#!/bin/sh
# Lay the engine out the way an Android APK ships it: a static aarch64 ELF
# named libcove.so under lib/arm64-v8a, which lands in nativeLibraryDir with
# the execute bit already set.
#
#   sh tools/package_for_app.sh            # -> out/android-app/lib/arm64-v8a/libcove.so
#   sh tools/package_for_app.sh OUTDIR
#   sh tools/package_for_app.sh --self-test
set -eu

die() { printf 'package_for_app: %s\n' "$*" >&2; exit 2; }

elf_aarch64() {
    [ -r "$1" ] && [ "$(wc -c < "$1")" -ge 64 ] || return 1
    ident=$(od -An -tx1 -N7 "$1" | tr -d ' \n')
    type_machine=$(od -An -tx1 -j16 -N4 "$1" | tr -d ' \n')
    [ "$ident" = 7f454c46020101 ] && [ "$type_machine" = 0200b700 ]
}

package() {
    outdir=${1:-}
    tools=$(cd "$(dirname "$0")" && pwd)
    proj=$(cd "$tools/.." && pwd)
    bin=${COVE_BIN:-$proj/out/cove-linux}
    [ -n "$outdir" ] || outdir=$proj/out/android-app
    [ -f "$bin" ] || die "engine binary not found: $bin (run: python3 -B build.py)"
    elf_aarch64 "$bin" || die "$bin is not an AArch64 ELF"
    [ ! -L "$outdir" ] && [ ! -L "$outdir/lib" ] && [ ! -L "$outdir/lib/arm64-v8a" ] || die 'symlink in output directory'
    dest=$outdir/lib/arm64-v8a
    mkdir -p "$dest"
    [ ! -L "$dest/libcove.so" ] && [ ! -d "$dest/libcove.so" ] || die 'invalid output target'
    staged=$(mktemp "$dest/.cove.XXXXXXXX")
    trap 'rm -f "$staged"' 0
    cp "$bin" "$staged"
    chmod 755 "$staged"
    mv -f "$staged" "$dest/libcove.so"
    trap - 0
    printf '%s\n' "$outdir/lib/arm64-v8a/libcove.so"
    printf 'package_for_app: copy lib/arm64-v8a/ into the APK sources and set\n' >&2
    printf 'package_for_app:   android:extractNativeLibs="true"\n' >&2
    printf 'package_for_app: so nativeLibraryDir/libcove.so stays executable.\n' >&2
}

self_test() {
    tools=$(cd "$(dirname "$0")" && pwd)
    proj=$(cd "$tools/.." && pwd)
    tmp=$(mktemp -d "$proj/out/pkg-self-test.XXXXXXXX")
    trap 'rm -rf "$tmp"' 0
    failures=0
    COVE_BIN=$proj/out/cove-linux sh "$0" "$tmp" >/dev/null || die 'package self-test failed'
    target=$tmp/lib/arm64-v8a/libcove.so
    if [ -f "$target" ]; then printf 'ok   shipped libcove.so exists\n'; else printf 'FAIL libcove.so missing\n'; failures=$((failures + 1)); fi
    if [ -x "$target" ]; then printf 'ok   libcove.so is executable\n'; else printf 'FAIL libcove.so lacks the execute bit\n'; failures=$((failures + 1)); fi
    if elf_aarch64 "$target" 2>/dev/null; then printf 'ok   payload is an AArch64 ELF\n'; else printf 'FAIL payload is not an AArch64 ELF\n'; failures=$((failures + 1)); fi
    printf 'x' > "$tmp/not-an-elf"
    if elf_aarch64 "$tmp/not-an-elf" 2>/dev/null; then printf 'FAIL accepted a non-ELF payload\n'; failures=$((failures + 1)); else printf 'ok   rejects a non-ELF payload\n'; fi
    cmp "$target" "$proj/out/cove-linux" || die 'staged binary differs'
    printf 'self-test: %s failure(s)\n' "$failures"
    [ "$failures" -eq 0 ]
}

case ${1:-} in
    --self-test) self_test ;;
    --) die "unexpected --" ;;
    *) package "$@" ;;
esac
