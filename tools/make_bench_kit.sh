#!/bin/sh
# Assemble the Cove vs PRoot benchmark kit: the native shell kit plus the PRoot
# binaries the AiCode app itself ships, so both engines run the identical
# workload on the identical rootfs with no manual APK surgery on the phone.
#
# usage: sh tools/make_bench_kit.sh [output.tar.gz]
set -eu
TOOLS=$(cd "$(dirname "$0")" && pwd)
PROJ=$(cd "$TOOLS/.." && pwd)
WORKSPACE=$(cd "$PROJ/.." && pwd)
STAGE=$WORKSPACE/build/work/cove-bench-stage
OUT=${1:-$PROJ/out/cove-linux-arm64-bench.tar.gz}
# Pinned AiCode build whose lib/arm64-v8a supplies the PRoot binaries.
APK=$WORKSPACE/build/apk/aicode-beta-f3090c7b.apk
LIBS=$PROJ/out/proot-libs
if [ ! -f "$LIBS/libproot.so" ]; then
    [ -f "$APK" ] || { echo "make_bench_kit: missing $APK for the PRoot binaries" >&2; exit 2; }
    mkdir -p "$LIBS"
    unzip -o -j "$APK" 'lib/arm64-v8a/libproot.so' 'lib/arm64-v8a/libproot-loader.so' \
        'lib/arm64-v8a/libproot-loader32.so' 'lib/arm64-v8a/libtalloc.so' \
        'lib/arm64-v8a/libandroid-shmem.so' -d "$LIBS" >/dev/null
fi
rm -rf "$STAGE"
mkdir -p "$STAGE"
trap 'rm -rf "$STAGE"' 0
tar -xzf "$PROJ/out/cove-linux-arm64-shell.tar.gz" -C "$STAGE"
mkdir -p "$STAGE/cove-linux-shell/proot"
cp "$LIBS"/libproot.so "$LIBS"/libproot-loader.so "$LIBS"/libproot-loader32.so \
   "$LIBS"/libtalloc.so "$LIBS"/libandroid-shmem.so "$STAGE/cove-linux-shell/proot/"
chmod 755 "$STAGE/cove-linux-shell/proot/libproot.so" \
          "$STAGE/cove-linux-shell/proot/libproot-loader.so" \
          "$STAGE/cove-linux-shell/proot/libproot-loader32.so"
chmod 644 "$STAGE/cove-linux-shell/proot/libtalloc.so" \
          "$STAGE/cove-linux-shell/proot/libandroid-shmem.so"
cat > "$STAGE/cove-linux-shell/proot/NOTICE.txt" <<'EOF'
These PRoot binaries are the ones bundled by the AiCode Android app
(lib/arm64-v8a of aicode-beta-f3090c7b.apk). They are included only so the
benchmark runs the same PRoot build the app itself uses.

PRoot is Copyright (C) 2015 STMicroelectronics and is distributed under the
GNU General Public License version 2 or later; the binaries are unmodified
copies taken from the app package.
EOF
tar -czf "$OUT" -C "$STAGE" cove-linux-shell
echo "assembled $OUT"
