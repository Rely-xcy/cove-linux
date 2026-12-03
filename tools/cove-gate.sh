#!/bin/sh
# Integration gate: prove the engine can install its seccomp filter and receive
# SIGSYS *in this very process environment* before any app-side work starts.
#
#   sh tools/cove-gate.sh path/to/libcove.so
#   COVE_BIN=... sh tools/cove-gate.sh
#   sh tools/cove-gate.sh --self-test
#
# Prints a machine-readable verdict on stdout and exits 0 (pass) or 1 (fail):
#   COVE_GATE=PASS
#   COVE_GATE=FAIL rc=125 reason=round-trip-unavailable
set -eu

die() { printf 'cove-gate: %s\n' "$*" >&2; exit 2; }

verdict() {
    bin=${1:-${COVE_BIN:-cove-linux}}
    [ -f "$bin" ] || { printf 'COVE_GATE=FAIL reason=binary-missing\n'; exit 1; }
    [ -x "$bin" ] || { printf 'COVE_GATE=FAIL reason=binary-not-executable\n'; exit 1; }

    set +e
    output=$("$bin" --check 2>&1)
    rc=$?
    set -e

    case $output in
        *"seccomp/SIGSYS round-trip OK"*)
            if [ "$rc" -eq 0 ]; then
                printf 'COVE_GATE=PASS\n'
                exit 0
            fi
            printf 'COVE_GATE=FAIL rc=%s reason=ok-line-but-bad-exit\n' "$rc"
            exit 1
            ;;
    esac

    reason=round-trip-unavailable
    case $output in
        *"errno 38"*|*"ENOSYS"*) reason=seccomp-unavailable-errno38 ;;
        *"cannot install"*) reason=install-failed ;;
    esac
    printf 'COVE_GATE=FAIL rc=%s reason=%s\n' "$rc" "$reason"
    printf '%s\n' "$output" >&2
    exit 1
}

self_test() {
    tools=$(cd "$(dirname "$0")" && pwd)
    proj=$(cd "$tools/.." && pwd)
    tmp=$proj/out/gate-self-test
    rm -rf "$tmp"
    mkdir -p "$tmp"
    failures=0

    check() {
        name=$1 expected=$2
        shift 2
        actual=$(sh "$0" "$@" 2>/dev/null) && status=0 || status=$?
        if [ "$actual" = "$expected" ]; then
            printf 'ok   %s\n' "$name"
        else
            printf 'FAIL %s: expected [%s] got [%s] (exit %s)\n' "$name" "$expected" "$actual" "$status"
            failures=$((failures + 1))
        fi
    }

    printf '#!/bin/sh\nprintf "%%s\\n" "cove-linux: seccomp/SIGSYS round-trip OK" >&2\nexit 0\n' > "$tmp/pass"
    printf '#!/bin/sh\nprintf "%%s\\n" "cove-linux: seccomp/SIGSYS round-trip OK" >&2\nexit 125\n' > "$tmp/bad-exit"
    printf '#!/bin/sh\nexit 0\n' > "$tmp/silent"
    printf '#!/bin/sh\nprintf "%%s\\n" "cove-linux: seccomp/SIGSYS round-trip unavailable; guest not started (errno 38)" >&2\nexit 125\n' > "$tmp/enosys"
    chmod 755 "$tmp/pass" "$tmp/bad-exit" "$tmp/silent" "$tmp/enosys"

    check "accepts a real round-trip" "COVE_GATE=PASS" "$tmp/pass"
    check "rejects OK-text with a bad exit code" "COVE_GATE=FAIL rc=125 reason=ok-line-but-bad-exit" "$tmp/bad-exit"
    check "rejects a silent success" "COVE_GATE=FAIL rc=0 reason=round-trip-unavailable" "$tmp/silent"
    check "names the errno-38 case" "COVE_GATE=FAIL rc=125 reason=seccomp-unavailable-errno38" "$tmp/enosys"
    check "reports a missing binary" "COVE_GATE=FAIL reason=binary-missing" "$tmp/absent"

    rm -rf "$tmp"
    printf 'self-test: %s failure(s)\n' "$failures"
    [ "$failures" -eq 0 ]
}

case ${1:-} in
    --self-test) self_test ;;
    "") die "usage: sh $0 [path/to/libcove.so] | --self-test" ;;
    *) verdict "$@" ;;
esac
