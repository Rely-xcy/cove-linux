#!/bin/sh
set -eu

if [ "$#" -eq 1 ] && [ "$1" = --local ]; then
    mode=LOCAL
    set -- env -i PATH="$PATH" LC_ALL=C TMPDIR="${TMPDIR:-/tmp}" /bin/sh -s
elif [ "$#" -eq 0 ]; then
    mode=ALPINE
    case $0 in */*) CDPATH= cd -P "${0%/*}/." ;; esac
    kit=$(pwd -P)
    rootfs=$kit/alpine-rootfs
    launcher=$kit/cove-linux
    [ -f "$launcher" ] && [ -x "$launcher" ] || {
        echo 'dev-smoke: missing executable cove-linux in the kit' >&2; exit 1
    }
    [ -d "$rootfs" ] && [ ! -L "$rootfs" ] || {
        echo 'dev-smoke: missing or symlinked alpine-rootfs in the kit' >&2; exit 1
    }
    "$launcher" --check
    set -- env -i PATH=/bin:/usr/bin LC_ALL=C TMPDIR=/tmp \
        "$launcher" --root-id --root "$rootfs" --bind /dev/null:/dev/null --cwd / -- /bin/sh -s
else
    echo 'usage: sh dev-smoke.sh [--local]' >&2
    exit 2
fi

# Feed the same program to both shells without putting a script into the rootfs.
output=$("$@" <<'GUEST'
set -eu
missing=
for tool in python3 node git cc; do
    command -v "$tool" >/dev/null 2>&1 || missing="$missing $tool"
done
if [ -n "$missing" ]; then
    echo "dev-smoke: missing tools:$missing" >&2
    exit 127
fi

umask 077
cd -P "$TMPDIR"
work=$(mktemp -d "$(pwd -P)/cove-dev.XXXXXXXX")
cleanup() {
    status=$?
    trap - 0
    cd / || exit 1
    # BusyBox rm can fail to stat read-only Git objects under an outer PRoot.
    python3 -I -B -S -c 'import shutil, sys; shutil.rmtree(sys.argv[1])' "$work" || status=1
    exit "$status"
}
trap cleanup 0
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
cd "$work"
export HOME="$work" TMPDIR="$work" GIT_CONFIG_NOSYSTEM=1

cat > answer.c <<'C'
#include <stdio.h>
int main(void) {
    printf("%d\n", 6 * 7);
    return 0;
}
C
echo '[dev] compile answer.c' >&2
cc answer.c -o answer
echo '[dev] Python subprocess' >&2
python3 -I -B -S - <<'PY'
import pathlib, subprocess
value = int(subprocess.check_output(["./answer"]))
print("cc:", value, sep="")
pathlib.Path("input.txt").write_text(str(value + 1))
print("python3:", value + 1, sep="")
PY
echo '[dev] Node.js file I/O' >&2
node - <<'JS'
const fs = require('fs');
const result = Number(fs.readFileSync('input.txt', 'utf8')) * 2;
fs.writeFileSync('result.txt', String(result));
console.log('node:' + result);
JS
echo '[dev] Git commit and read-back' >&2
export GIT_DIR="$work/.git" GIT_WORK_TREE="$work"
git init -q --template=
git add result.txt
git -c user.name=Cove -c user.email=cove@example.invalid commit -q -m smoke
committed=$(git show HEAD:result.txt)
printf 'git:%s\n' "$committed"
GUEST
)
printf '%s\n' "$output"
[ "$output" = 'cc:42
python3:43
node:86
git:86' ] || { echo 'dev-smoke: unexpected workload output' >&2; exit 1; }
printf '%s DEV PASS\n' "$mode"
