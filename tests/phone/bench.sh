#!/bin/sh
set -eu

case $# in
    0) proot=$(command -v proot) || proot= ;;
    1) proot=$1; [ -n "$proot" ] || { echo 'bench: empty PRoot path' >&2; exit 2; } ;;
    *) echo 'usage: sh bench.sh [path/to/proot-or-nativeLibDir]' >&2; exit 2 ;;
esac
case $0 in */*) CDPATH= cd -P "${0%/*}/." ;; esac
proot_dir=
proot_loader=${PROOT_LOADER:-}
proot_loader32=${PROOT_LOADER_32:-}
proot_libpath=${LD_LIBRARY_PATH:-}
if [ -n "$proot" ]; then
    case $proot in /*) ;; *) proot=$(pwd -P)/$proot ;; esac
    case $proot in
        */libproot.so) proot_dir=${proot%/*} ;;
        *) if [ -d "$proot" ]; then proot_dir=$(CDPATH= cd -P "$proot" && pwd -P); fi ;;
    esac
    if [ -n "$proot_dir" ]; then
        proot_dir=$(CDPATH= cd -P "$proot_dir" && pwd -P)
        proot="$proot_dir/libproot.so"
        [ -n "$proot_loader" ] || proot_loader="$proot_dir/libproot-loader.so"
        [ -n "$proot_loader32" ] || proot_loader32="$proot_dir/libproot-loader32.so"
        [ -n "$proot_libpath" ] || proot_libpath="$proot_dir:/system/lib64:/system/lib"
        for component in libproot-loader.so libproot-loader32.so libtalloc.so libandroid-shmem.so; do
            [ -f "$proot_dir/$component" ] || { echo "bench: missing $proot_dir/$component" >&2; exit 2; }
        done
        [ -f "$proot" ] && [ -x "$proot" ] || { echo "bench: $proot is missing or not executable (preserve/add its executable bit)" >&2; exit 126; }
        for loader in libproot-loader.so libproot-loader32.so; do
            [ -x "$proot_dir/$loader" ] || { echo "bench: $proot_dir/$loader is not executable" >&2; exit 126; }
        done
        proot_loader="$proot_dir/libproot-loader.so"
        proot_loader32="$proot_dir/libproot-loader32.so"
        proot_libpath="$proot_dir:/system/lib64:/system/lib"
    else
        [ -f "$proot" ] && [ -x "$proot" ] || { echo 'bench: PRoot path is not an executable file or native-library directory' >&2; exit 126; }
        proot_dir=${proot%/*}
        for candidate in "$proot_dir" "$proot_dir/../lib"; do
            if [ -f "$candidate/libproot-loader.so" ] && [ -f "$candidate/libproot-loader32.so" ]; then
                proot_loader="$candidate/libproot-loader.so"
                proot_loader32="$candidate/libproot-loader32.so"
                proot_dir=$(CDPATH= cd -P "$candidate" && pwd -P)
                proot_libpath="$proot_dir:/system/lib64:/system/lib"
                break
            fi
        done
    fi
fi
./cove-linux --check >&2
kit=$(pwd -P)
root=$kit/rootfs
if [ -n "$proot" ]; then
    mode='Cove vs PRoot (default performance settings), alternating first backend'
    runtime_tmp=$(mktemp -d "$root/tmp/.bench.XXXXXX")
    trap 'rm -rf "$runtime_tmp"' 0
    trap 'exit 129' HUP
    trap 'exit 130' INT
    trap 'exit 143' TERM
else
    mode='Cove only: proot not found in PATH; no comparison'
    runtime_tmp=/tmp
fi

launch() {
    if [ "$backend" = proot ]; then
        set -- "PROOT_TMP_DIR=$runtime_tmp" "$@"
        if [ -n "$proot_loader" ]; then set -- "PROOT_LOADER=$proot_loader" "$@"; fi
        if [ -n "$proot_loader32" ]; then set -- "PROOT_LOADER_32=$proot_loader32" "$@"; fi
        if [ -n "$proot_libpath" ]; then set -- "LD_LIBRARY_PATH=$proot_libpath" "$@"; fi
        if [ "${ANDROID_ROOT+x}" = x ]; then set -- "ANDROID_ROOT=$ANDROID_ROOT" "$@"; fi
        if [ "${ANDROID_DATA+x}" = x ]; then set -- "ANDROID_DATA=$ANDROID_DATA" "$@"; fi
        if [ "${ANDROID_STORAGE+x}" = x ]; then set -- "ANDROID_STORAGE=$ANDROID_STORAGE" "$@"; fi
        if [ "${ANDROID_ART_ROOT+x}" = x ]; then set -- "ANDROID_ART_ROOT=$ANDROID_ART_ROOT" "$@"; fi
        if [ "${ANDROID_I18N_ROOT+x}" = x ]; then set -- "ANDROID_I18N_ROOT=$ANDROID_I18N_ROOT" "$@"; fi
        if [ "${ANDROID_TZDATA_ROOT+x}" = x ]; then set -- "ANDROID_TZDATA_ROOT=$ANDROID_TZDATA_ROOT" "$@"; fi
        if [ "${ANDROID_ASSETS+x}" = x ]; then set -- "ANDROID_ASSETS=$ANDROID_ASSETS" "$@"; fi
        if [ "${ASEC_MOUNTPOINT+x}" = x ]; then set -- "ASEC_MOUNTPOINT=$ASEC_MOUNTPOINT" "$@"; fi
        if [ "${EXTERNAL_STORAGE+x}" = x ]; then set -- "EXTERNAL_STORAGE=$EXTERNAL_STORAGE" "$@"; fi
    fi
    env -i PATH=/bin HOME=/root LC_ALL=C TMPDIR=/tmp "$@"
}

guest_setup='unset PROOT_TMP_DIR PROOT_LOADER PROOT_LOADER_32
export TMPDIR=/tmp'

read_body='n=$1
while :; do
    case $n in 0) break ;; esac
    for path in "$2" ../data/message; do
        IFS= read -r line < "$path" || exit 21
        case $line in cove-shell-data) ;; *) exit 22 ;; esac
    done
    n=$((n - 1))
done'
exec_body='n=$1
while :; do
    case $n in 0) break ;; esac
    /bin/sh -c "$2" bench-child "two words" || exit $?
    n=$((n - 1))
done'
child_body='case "$#:$0:$1:$PWD:$HOME" in "1:bench-child:two words:/work:/root") exit 0 ;; *) exit 23 ;; esac'
stat_body='/work/bench-stat "$1" || exit $?'

report() {
    name=$1 engine=$2; shift 2
    samples=$*
    sorted=$(printf '%s\n' "$@" | LC_ALL=C sort -n) || return $?
    set -- $sorted
    [ "$#" -eq 5 ] || { echo 'bench: incomplete sample set' >&2; return 1; }
    printf '%s %s samples_us=[%s] median_us=%s\n' "$name" "$engine" "$samples" "$3"
}

run_case() {
    label=$1 source_body=$2 count=$3 argument=$4
    cove_samples= proot_samples=
    for round in warmup 1 2 3 4 5; do
        code="$guest_setup
$source_body"
        case $round in
            warmup) code="$code
printf %s bench-warm-ok"; order='proot cove' ;;
            1|3|5) order='cove proot' ;;
            *) order='proot cove' ;;
        esac
        for backend in $order; do
            set -- /bin/sh -c "$code" bench "$count" "$argument"
            case $backend in
                cove) set -- ./cove-linux --root-id --root "$root" --bind /dev:/dev --bind /proc:/proc --bind /sys:/sys --bind /system:/system --cwd /work -- "$@" ;;
                proot) [ -n "$proot" ] || continue; set -- "$proot" -r "$root" -b /dev -b /proc -b /sys -b /system -0 -w /work "$@" ;;
            esac
            if [ "$round" != warmup ]; then set -- ./bench-time "$@"; fi
            value=$(launch "$@") || {
                rc=$?; printf 'bench: %s/%s %s failed (status %s); no results\n' "$label" "$backend" "$round" "$rc" >&2; return "$rc"
            }
            if [ "$round" = warmup ]; then
                [ "$value" = bench-warm-ok ] || { echo "bench: $label/$backend warmup marker missing or unexpected" >&2; return 1; }
                continue
            fi
            case $value in ''|*[!0123456789]*) echo "bench: $label/$backend invalid timer output" >&2; return 1 ;; esac
            case $backend in
                cove) cove_samples="$cove_samples $value" ;;
                proot) proot_samples="$proot_samples $value" ;;
            esac
        done
    done
    report "$label" cove $cove_samples || return $?
    if [ -n "$proot" ]; then report "$label" proot $proot_samples; fi
}

reads=$(run_case path-read-64 "$read_body" 32 /data/message) || exit $?
execs=$(run_case shell-exec-8 "$exec_body" 8 "$child_body") || exit $?
stats=$(run_case newfstatat-512 "$stat_body" 256 '') || exit $?
printf '%s\n' "$mode" 'Wall time per command (us): one warmup + five measured rounds per workload/backend.' "$reads" "$execs" "$stats"
