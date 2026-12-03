#!/bin/sh
# Guest environment plumbing the engine deliberately does not do itself:
# write a validated /etc/resolv.conf into a rootfs, and print the bind line the
# launcher should use for /dev/null.
#
#   sh tools/cove-env.sh --rootfs /path/rootfs --dns "192.0.2.53 2001:db8::53"
#   sh tools/cove-env.sh --rootfs /path/rootfs --resolver /etc/resolv.conf
#   sh tools/cove-env.sh --self-test
#
# Prints COVE_BIND=/dev/null:/dev/null on success.
set -eu

die() { printf 'cove-env: %s\n' "$*" >&2; exit 2; }

valid_v4() {
    case $1 in
        *[!0-9.]*|"") return 1 ;;
    esac
    old_ifs=$IFS; IFS=.; set -- $1; IFS=$old_ifs
    [ "$#" -eq 4 ] || return 1
    for octet do
        case $octet in ""|*[!0-9]*) return 1 ;; esac
        [ "${#octet}" -le 3 ] || return 1
        [ "$((0 + octet))" -le 255 ] || return 1
    done
    return 0
}

valid_v6() {
    case $1 in
        *:*) ;;
        *) return 1 ;;
    esac
    case $1 in
        *[!0-9a-fA-F:.]*) return 1 ;;
    esac
    case $1 in
        *:::*|*:.:*|*.:*) return 1 ;;
    esac
    return 0
}

write_resolv() {
    rootfs=
    dns=
    resolver=
    while [ "$#" -gt 0 ]; do
        case $1 in
            --rootfs) [ "$#" -ge 2 ] || die "--rootfs needs a value"; rootfs=$2; shift 2 ;;
            --rootfs=*) rootfs=${1#--rootfs=}; shift ;;
            --dns) [ "$#" -ge 2 ] || die "--dns needs a value"; dns=$2; shift 2 ;;
            --resolver) [ "$#" -ge 2 ] || die "--resolver needs a value"; resolver=$2; shift 2 ;;
            *) die "unexpected argument: $1" ;;
        esac
    done
    [ -n "$rootfs" ] || die "--rootfs is required"
    [ -d "$rootfs/etc" ] || die "$rootfs/etc is not a directory"
    [ -n "$dns" ] && [ -n "$resolver" ] && die "use either --dns or --resolver, not both"
    if [ -n "$resolver" ]; then
        [ -f "$resolver" ] && [ -r "$resolver" ] || die "resolver file is not readable: $resolver"
        dns=$(sed -n 's/^[[:space:]]*nameserver[[:space:]]\{1,\}\([^[:space:]]*\).*/\1/p' "$resolver")
    fi
    [ -n "$dns" ] || die "no nameserver provided (use --dns or --resolver)"

    target=$rootfs/etc/resolv.conf
    if [ -L "$target" ]; then die "refusing to replace a symlinked $target"; fi

    staged=$rootfs/etc/.resolv.conf.cove
    : > "$staged"
    count=0
    for address in $dns; do
        if valid_v4 "$address" || valid_v6 "$address"; then
            printf 'nameserver %s\n' "$address" >> "$staged"
            count=$((count + 1))
        else
            rm -f "$staged"
            die "rejected nameserver: $address"
        fi
    done
    [ "$count" -gt 0 ] || { rm -f "$staged"; die "no usable nameserver"; }
    mv "$staged" "$target"
    printf 'wrote %s nameserver(s) to %s\n' "$count" "$target" >&2
    printf 'COVE_BIND=/dev/null:/dev/null\n'
}

self_test() {
    tools=$(cd "$(dirname "$0")" && pwd)
    proj=$(cd "$tools/.." && pwd)
    tmp=$proj/out/env-self-test
    rm -rf "$tmp"
    mkdir -p "$tmp/rootfs/etc"
    failures=0

    if sh "$0" --rootfs "$tmp/rootfs" --dns "192.0.2.53 2001:db8::53" >/dev/null 2>&1; then
        got=$(cat "$tmp/rootfs/etc/resolv.conf")
        expected=$(printf 'nameserver 192.0.2.53\nnameserver 2001:db8::53')
        if [ "$got" = "$expected" ]; then printf 'ok   writes valid v4 + v6\n'; else printf 'FAIL got: %s\n' "$got"; failures=$((failures + 1)); fi
    else
        printf 'FAIL rejected a valid dns list\n'; failures=$((failures + 1))
    fi

    if sh "$0" --rootfs "$tmp/rootfs" --dns "999.1.1.1" >/dev/null 2>&1; then
        printf 'FAIL accepted an out-of-range address\n'; failures=$((failures + 1))
    else
        printf 'ok   rejects an out-of-range address\n'
    fi

    printf 'nameserver 192.0.2.9\nsearch example.test\n' > "$tmp/resolv.in"
    if sh "$0" --rootfs "$tmp/rootfs" --resolver "$tmp/resolv.in" >/dev/null 2>&1; then
        got=$(cat "$tmp/rootfs/etc/resolv.conf")
        if [ "$got" = "nameserver 192.0.2.9" ]; then printf 'ok   extracts nameserver from a resolver file\n'; else printf 'FAIL got: %s\n' "$got"; failures=$((failures + 1)); fi
    else
        printf 'FAIL rejected a valid resolver file\n'; failures=$((failures + 1))
    fi

    rm -f "$tmp/rootfs/etc/resolv.conf"
    ln -s /tmp/elsewhere "$tmp/rootfs/etc/resolv.conf"
    if sh "$0" --rootfs "$tmp/rootfs" --dns "192.0.2.53" >/dev/null 2>&1; then
        printf 'FAIL replaced a symlinked resolv.conf\n'; failures=$((failures + 1))
    else
        printf 'ok   refuses a symlinked resolv.conf\n'
    fi

    rm -rf "$tmp"
    printf 'self-test: %s failure(s)\n' "$failures"
    [ "$failures" -eq 0 ]
}

case ${1:-} in
    --self-test) self_test ;;
    "") die "usage: sh $0 --rootfs DIR (--dns \"IP...\" | --resolver FILE)" ;;
    *) write_resolv "$@" ;;
esac
