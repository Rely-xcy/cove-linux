#!/bin/sh
# Reference adapter for Cove's invocation contract.
#
# Turns a container profile into the exact argv Cove expects, so the embedding
# app can compare its own implementation against a known-good one. Prints one
# argv element per line, which is unambiguous for paths containing spaces.
#
#   COVE_BIN=cove-linux COVE_ROOT=/data/.../rootfs COVE_CWD=/work \
#   COVE_ROOT_ID=1 COVE_BINDS='/dev:/dev
#   /proc:/proc' sh tools/cove-invocation.sh -- /bin/sh -c 'echo hi'
#
#   sh tools/cove-invocation.sh --self-test
set -eu

die() { printf 'cove-invocation: %s\n' "$*" >&2; exit 2; }

check_absolute() {
    case $1 in
        /*) ;;
        *) die "path must be absolute: $1" ;;
    esac
}

render() {
    [ -n "${COVE_ROOT:-}" ] || die "COVE_ROOT is required"
    check_absolute "$COVE_ROOT"
    cwd=${COVE_CWD:-/}
    check_absolute "$cwd"
    root_id=${COVE_ROOT_ID:-1}
    case $root_id in
        0|1) ;;
        *) die "COVE_ROOT_ID must be 0 or 1, got: $root_id" ;;
    esac
    [ "$#" -gt 0 ] || die "a guest command is required after --"

    printf '%s\n' "${COVE_BIN:-cove-linux}"
    if [ "$root_id" = 1 ]; then
        printf '%s\n' --root-id
    fi
    printf '%s\n' --root "$COVE_ROOT"

    old_ifs=$IFS
    IFS='
'
    set -f
    for bind in ${COVE_BINDS:-}; do
        case $bind in
            *:*)
                host=${bind%%:*}
                guest=${bind#*:}
                case $guest in
                    "") guest=$host ;;
                    *:*) die "bind guest may not contain ':': $bind" ;;
                esac
                ;;
            *) host=$bind; guest=$bind ;;
        esac
        check_absolute "$host"
        check_absolute "$guest"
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
    actual=$(render "$@" 2>&1) && status=0 || status=$?
    if [ "$status" -ne 0 ]; then
        printf 'FAIL %s: adapter exited %s: %s\n' "$name" "$status" "$actual"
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
    if err=$(render "$@" 2>&1 >/dev/null); then
        printf 'FAIL %s: accepted an invalid profile\n' "$name"
        return 1
    fi
    case $err in
        *cove-invocation:*) printf 'ok   %s (%s)\n' "$name" "${err#cove-invocation: }" ;;
        *) printf 'FAIL %s: rejected for the wrong reason: %s\n' "$name" "$err"; return 1 ;;
    esac
}

self_test() {
    failures=0
    unset COVE_BINDS COVE_CWD COVE_ROOT_ID COVE_BIN

    COVE_ROOT=/rootfs
    expect minimal "$(printf '%s\n' cove-linux --root-id --root /rootfs --cwd / -- /bin/sh)" /bin/sh || failures=$((failures + 1))
    COVE_ROOT_ID=0
    expect "root-id off" "$(printf '%s\n' cove-linux --root /rootfs --cwd / -- /bin/sh)" /bin/sh || failures=$((failures + 1))
    COVE_ROOT_ID=1
    COVE_CWD=/work
    expect "explicit cwd" "$(printf '%s\n' cove-linux --root-id --root /rootfs --cwd /work -- /bin/sh)" /bin/sh || failures=$((failures + 1))
    COVE_CWD=/
    COVE_BINDS='/dev:/dev
/proc:/proc'
    expect "two binds" "$(printf '%s\n' cove-linux --root-id --root /rootfs --bind /dev:/dev --bind /proc:/proc --cwd / -- /bin/sh)" /bin/sh || failures=$((failures + 1))
    COVE_BINDS='/dev/null'
    expect "host-only bind mirrors the host path" "$(printf '%s\n' cove-linux --root-id --root /rootfs --bind /dev/null:/dev/null --cwd / -- /bin/sh)" /bin/sh || failures=$((failures + 1))
    COVE_BINDS=
    expect "command with spaces survives" "$(printf '%s\n' cove-linux --root-id --root /rootfs --cwd / -- /bin/sh '-c' 'echo two words')" /bin/sh -c 'echo two words' || failures=$((failures + 1))
    COVE_BIN=cove-linux-arm64
    expect "custom binary name" "$(printf '%s\n' cove-linux-arm64 --root-id --root /rootfs --cwd / -- /bin/sh)" /bin/sh || failures=$((failures + 1))

    COVE_BIN=
    COVE_ROOT=relative/rootfs
    expect_rejects "rejects a relative rootfs" /bin/sh || failures=$((failures + 1))
    COVE_ROOT=/rootfs
    COVE_CWD=work
    expect_rejects "rejects a relative cwd" /bin/sh || failures=$((failures + 1))
    COVE_CWD=/
    COVE_ROOT_ID=yes
    expect_rejects "rejects a non 0/1 root-id flag" /bin/sh || failures=$((failures + 1))
    COVE_ROOT_ID=1
    COVE_BINDS='/host:/guest:/extra'
    expect_rejects "rejects a bind with two colons" /bin/sh || failures=$((failures + 1))
    COVE_BINDS=
    expect_rejects "rejects an empty command" || failures=$((failures + 1))

    printf '%s\n' "self-test: $failures failure(s)"
    [ "$failures" -eq 0 ]
}

case ${1:-} in
    --self-test) self_test ;;
    --) shift; render "$@" ;;
    "") die "usage: COVE_ROOT=... sh $0 -- CMD [ARGS...] | --self-test" ;;
    *) die "unexpected argument: $1 (use -- before the guest command)" ;;
esac
