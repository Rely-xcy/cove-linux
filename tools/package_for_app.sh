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
    # e_ident 0x7f ELF, then e_machine (2 bytes, little endian) == 0xB7
    magic=$(od -An -tx1 -N4 "$1" 2>/dev/null | tr -d ' \n')
    [ "$magic" = "7f454c46" ] || return 1
    machine=$(od -An -tu2 -j18 -N2 "$1" 2>/dev/null | tr -d ' \n')
    [ "$machine" = "183" ] || return 1
    return 0
}

package() {
    outdir=${1:-}
    tools=$(cd "$(dirname "$0")" && pwd)
    proj=$(cd "$tools/.." && pwd)
    bin=${COVE_BIN:-$proj/out/cove-linux}
    [ -n "$outdir" ] || outdir=$proj/out/android-app
    [ -f "$bin" ] || die "engine binary not found: $bin (run: python3 -B build.py)"
    elf_aarch64 "$bin" || die "$bin is not an AArch64 ELF"
    mkdir -p "$outdir/lib/arm64-v8a"
    cp "$bin" "$outdir/lib/arm64-v8a/libcove.so"
    chmod 755 "$outdir/lib/arm64-v8a/libcove.so"
    printf '%s\n' "$outdir/lib/arm64-v8a/libcove.so"
    printf 'package_for_app: copy lib/arm64-v8a/ into the APK sources and set\n' >&2
    printf 'package_for_app:   android:extractNativeLibs="true"\n' >&2
    printf 'package_for_app: so nativeLibraryDir/libcove.so stays executable.\n' >&2
}

self_test() {
    tools=$(cd "$(dirname "$0")" && pwd)
    proj=$(cd "$tools/.." && pwd)
    tmp=$proj/out/pkg-self-test
    rm -rf "$tmp"
    failures=0
    if COVE_BIN=$proj/out/cove-linux sh "$0" "$tmp" >/dev/null 2>&1; then :; fi
    target=$tmp/lib/arm64-v8a/libcove.so
    if [ -f "$target" ]; then printf 'ok   shipped libcove.so exists\n'; else printf 'FAIL libcove.so missing\n'; failures=$((failures + 1)); fi
    if [ -x "$target" ]; then printf 'ok   libcove.so is executable\n'; else printf 'FAIL libcove.so lacks the execute bit\n'; failures=$((failures + 1)); fi
    if elf_aarch64 "$target" 2>/dev/null; then printf 'ok   payload is an AArch64 ELF\n'; else printf 'FAIL payload is not an AArch64 ELF\n'; failures=$((failures + 1)); fi
    printf 'x' > "$tmp/not-an-elf"
    if elf_aarch64 "$tmp/not-an-elf" 2>/dev/null; then printf 'FAIL accepted a non-ELF payload\n'; failures=$((failures + 1)); else printf 'ok   rejects a non-ELF payload\n'; fi
    rm -rf "$tmp"
    printf 'self-test: %s failure(s)\n' "$failures"
    [ "$failures" -eq 0 ]
}

case ${1:-} in
    --self-test) self_test ;;
    --) die "unexpected --" ;;
    *) package "$@" ;;
esac
