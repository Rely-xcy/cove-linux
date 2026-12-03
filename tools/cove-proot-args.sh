#!/bin/sh
# PRoot-compatible front end: accept the argv an app already builds for PRoot
# and print the equivalent Cove argv, one element per line. This is what makes
# a mode switch cheap: the app keeps its PRoot argument builder and only swaps
# the executable it launches.
#
#   sh tools/cove-proot-args.sh -r /rootfs -0 -b /dev/null -w /work -- /bin/sh -c 'echo hi'
#   COVE_BIN=./libcove.so sh tools/cove-proot-args.sh -r /rootfs -- /bin/sh
#   sh tools/cove-proot-args.sh --self-test
#
# Accepted PRoot flags: -r/--rootfs, -b/--bind, -w/--cwd, -0, plus the no-op
# --link2symlink, --kill-on-exit, -v, -q. Anything else is rejected rather than
# silently dropped.
set -eu

die() { printf 'cove-proot-args: %s\n' "$*" >&2; exit 2; }

translate() {
    root=
    cwd=/
    root_id=0
    binds=
    have_command=0
    while [ "$#" -gt 0 ]; do
        case $1 in
            -r|--rootfs)
                [ "$#" -ge 2 ] || die "$1 needs a value"
                root=$2; shift 2 ;;
            --rootfs=*)
                root=${1#--rootfs=}; shift ;;
            -b|--bind)
                [ "$#" -ge 2 ] || die "$1 needs a value"
                binds="$binds
$2"; shift 2 ;;
            --bind=*)
                binds="$binds
${1#--bind=}"; shift ;;
            -w|--cwd)
                [ "$#" -ge 2 ] || die "$1 needs a value"
                cwd=$2; shift 2 ;;
            --cwd=*)
                cwd=${1#--cwd=}; shift ;;
            -0)
                root_id=1; shift ;;
            --link2symlink|--kill-on-exit|-v|-q)
                shift ;;
            --)
                shift; have_command=1; break ;;
            *)
                die "unsupported PRoot flag: $1" ;;
        esac
    done
    [ -n "$root" ] || die "-r/--rootfs is required"
    [ "$have_command" = 1 ] && [ "$#" -gt 0 ] || die "a guest command is required after --"
    case $root in /*) ;; *) die "rootfs must be absolute: $root" ;; esac
    case $cwd in /*) ;; *) die "cwd must be absolute: $cwd" ;; esac

    printf '%s\n' "${COVE_BIN:-cove-linux}"
    [ "$root_id" = 1 ] && printf '%s\n' --root-id
    printf '%s\n' --root "$root"

    old_ifs=$IFS
    IFS='
'
    set -f
    for spec in $binds; do
        case $spec in
            *:*)
                host=${spec%%:*}
                guest=${spec#*:}
                case $guest in
                    "") guest=$host ;;
                    *:*) die "bind guest may not contain ':': $spec" ;;
                esac
                ;;
            *) host=$spec; guest=$spec ;;
        esac
        case $host in /*) ;; *) die "bind host must be absolute: $host" ;; esac
        case $guest in /*) ;; *) die "bind guest must be absolute: $guest" ;; esac
        printf '%s\n' --bind "$host:$guest"
    done
    set +f
    IFS=$old_ifs

    printf '%s\n' --cwd "$cwd" --
    for argument do
        printf '%s\n' "$argument"
    done
}

expect() {
    name=$1 expected=$2
    shift 2
    actual=$(translate "$@" 2>&1) && status=0 || status=$?
    if [ "$status" -ne 0 ]; then
        printf 'FAIL %s: exited %s: %s\n' "$name" "$status" "$actual"
        return 1
    fi
    if [ "$actual" != "$expected" ]; then
        printf 'FAIL %s\n  expected: %s\n  actual:   %s\n' "$name" "$expected" "$actual"
        return 1
    fi
    printf 'ok   %s\n' "$name"
}

expect_rejects() {
    name=$1
    shift
    if err=$(translate "$@" 2>&1 >/dev/null); then
        printf 'FAIL %s: accepted an invalid invocation\n' "$name"
        return 1
    fi
    case $err in
        *cove-proot-args:*) printf 'ok   %s (%s)\n' "$name" "${err#cove-proot-args: }" ;;
        *) printf 'FAIL %s: wrong reason: %s\n' "$name" "$err"; return 1 ;;
    esac
}

self_test() {
    failures=0
    unset COVE_BIN
    expect "root only" "$(printf '%s\n' cove-linux --root /rootfs --cwd / -- /bin/sh)" -r /rootfs -- /bin/sh || failures=$((failures + 1))
    expect "root-id" "$(printf '%s\n' cove-linux --root-id --root /rootfs --cwd / -- /bin/sh)" -r /rootfs -0 -- /bin/sh || failures=$((failures + 1))
    expect "cwd" "$(printf '%s\n' cove-linux --root /rootfs --cwd /work -- /bin/sh)" -r /rootfs -w /work -- /bin/sh || failures=$((failures + 1))
    expect "host-only bind" "$(printf '%s\n' cove-linux --root /rootfs --bind /dev/null:/dev/null --cwd / -- /bin/sh)" -r /rootfs -b /dev/null -- /bin/sh || failures=$((failures + 1))
    expect "explicit bind" "$(printf '%s\n' cove-linux --root /rootfs --bind /dev:/dev --cwd / -- /bin/sh)" -r /rootfs -b /dev:/dev -- /bin/sh || failures=$((failures + 1))
    expect "two binds" "$(printf '%s\n' cove-linux --root /rootfs --bind /dev:/dev --bind /proc:/proc --cwd / -- /bin/sh)" -r /rootfs -b /dev:/dev -b /proc:/proc -- /bin/sh || failures=$((failures + 1))
    expect "no-op flags tolerated" "$(printf '%s\n' cove-linux --root /rootfs --cwd / -- /bin/sh)" -r /rootfs --link2symlink --kill-on-exit -v -q -- /bin/sh || failures=$((failures + 1))
    expect "args with spaces" "$(printf '%s\n' cove-linux --root /rootfs --cwd / -- /bin/sh -c 'echo two words')" -r /rootfs -- /bin/sh -c 'echo two words' || failures=$((failures + 1))
    expect "long flags" "$(printf '%s\n' cove-linux --root-id --root /rootfs --bind /dev:/dev --cwd /work -- /bin/sh)" --rootfs=/rootfs -0 --bind=/dev:/dev --cwd=/work -- /bin/sh || failures=$((failures + 1))
    expect_rejects "unknown flag" -r /rootfs -X -- /bin/sh || failures=$((failures + 1))
    expect_rejects "missing command" -r /rootfs -- || failures=$((failures + 1))
    expect_rejects "relative rootfs" -r rootfs -- /bin/sh || failures=$((failures + 1))
    expect_rejects "relative cwd" -r /rootfs -w work -- /bin/sh || failures=$((failures + 1))
    expect_rejects "bind with two colons" -r /rootfs -b /h:/g:/x -- /bin/sh || failures=$((failures + 1))
    printf 'self-test: %s failure(s)\n' "$failures"
    [ "$failures" -eq 0 ]
}

case ${1:-} in
    --self-test) self_test ;;
    "") die "usage: sh $0 -r ROOTFS [-0] [-b H[:G]]... [-w DIR] -- CMD [ARGS...] | --self-test" ;;
    *) translate "$@" ;;
esac
