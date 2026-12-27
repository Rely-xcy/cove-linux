#!/bin/sh
# Build tests/root_id_dac_check.c against a chosen src/ tree and run it on a
# fresh fixture rootfs, so the guest-root DAC assertions can be shown to fail
# without the feature (negative control) as well as pass with it.
#
# usage: sh tools/dac_matrix.sh <src-dir> <label>
#   e.g. sh tools/dac_matrix.sh src feature
set -eu
SRC=$1
LABEL=$2
TOOLS=$(cd "$(dirname "$0")" && pwd)
PROJ=$(cd "$TOOLS/.." && pwd)
WORKSPACE=$(cd "$PROJ/.." && pwd)
WORK=$WORKSPACE/build/work/cove-dac-matrix
CC=${CC:-gcc}
FLAGS="-g -fno-pie -mgeneral-regs-only -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables"
OUT=$WORK/$LABEL
ROOT=$WORK/$LABEL-root
rm -rf "$OUT" "$ROOT"
mkdir -p "$OUT"
$CC $FLAGS -I "$PROJ/$SRC" -c "$PROJ/tests/root_id_dac_check.c" -o "$OUT/main.o"
$CC -fno-pie -mgeneral-regs-only -c "$PROJ/$SRC/start.S" -o "$OUT/start.o"
$CC $FLAGS -I "$PROJ/$SRC" -c "$PROJ/$SRC/runtime.c" -o "$OUT/runtime.o"
$CC $FLAGS -I "$PROJ/$SRC" -c "$PROJ/$SRC/path.c" -o "$OUT/path.o"
$CC $FLAGS -I "$PROJ/$SRC" -c "$PROJ/$SRC/dispatch.c" -o "$OUT/dispatch.o"
$CC "$OUT/main.o" "$OUT/start.o" "$OUT/runtime.o" "$OUT/path.o" "$OUT/dispatch.o" \
    -nostdlib -static -no-pie -Wl,--wrap=c_syscall -Wl,-e,_start -Wl,-z,noexecstack -o "$OUT/probe"
mkdir -p "$ROOT"
printf 'cove-sealed-data\n' > "$ROOT/sealed"
chmod 000 "$ROOT/sealed"
mkdir -p "$ROOT/locked"
printf 'cove-locked-data\n' > "$ROOT/locked/open"
chmod 644 "$ROOT/locked/open"
chmod 000 "$ROOT/locked"
printf 'cove-plain-data\n' > "$ROOT/plain"
chmod 644 "$ROOT/plain"
set +e
"$OUT/probe" "$ROOT"
RC=$?
set -e
echo "label=$LABEL rc=$RC"
exit "$RC"
