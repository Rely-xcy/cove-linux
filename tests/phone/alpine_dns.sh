#!/bin/sh
set -eu

if [ "$#" -gt 2 ] || [ "$#" -lt 1 ]; then
    echo 'usage: sh alpine-dns.sh ROOTFS [resolv.conf]' >&2
    exit 2
fi
root=$1
[ ! -L "$root" ] && [ ! -L "$root/etc" ] && [ -d "$root/etc" ] || { echo "alpine-dns: missing or symlinked $root/etc" >&2; exit 1; }
filter_nameservers() {
    awk '
        function valid_ipv4(address, parts, count, i) {
            count = split(address, parts, /[.]/)
            if (count != 4) return 0
            for (i = 1; i <= 4; i++) {
                if (parts[i] !~ /^[0-9]+$/ || parts[i] + 0 > 255) return 0
            }
            return 1
        }
        function valid_ipv6(address, parts, count, i, groups, compressed) {
            if (address !~ /^[0-9A-Fa-f:]+$/ || index(address, ":") == 0 ||
                address ~ /:::/ || address ~ /.*::.*::/) return 0
            compressed = index(address, "::") != 0
            groups = split(address, parts, /[:]/)
            count = 0
            for (i = 1; i <= groups; i++) {
                if (parts[i] == "") continue
                if (length(parts[i]) > 4 || parts[i] !~ /^[0-9A-Fa-f]+$/) return 0
                count++
            }
            if (compressed) return count < 8
            if (groups != 8) return 0
            for (i = 1; i <= groups; i++) if (parts[i] == "") return 0
            return count == 8
        }
        function valid_ip(address) {
            return valid_ipv4(address) || valid_ipv6(address)
        }
        $1 == "nameserver" && NF >= 2 && valid_ip($2) { print "nameserver " $2 }
    ' "$@"
}
source=
nameservers=
if [ "$#" -eq 2 ]; then
    source=$2
    [ -f "$source" ] && [ -r "$source" ] || { echo 'alpine-dns: resolver file is not readable' >&2; exit 1; }
elif [ -n "${ANDROID_DNS-}" ]; then
    for address in $ANDROID_DNS; do
        case $address in ''|*[!0123456789ABCDEFabcdef:.]*) continue ;; esac
        nameservers="$nameservers
nameserver $address"
    done
else
    getprop_bin=$(command -v getprop 2>/dev/null || true)
    [ -n "$getprop_bin" ] || [ ! -x /system/bin/getprop ] || getprop_bin=/system/bin/getprop
    if [ -n "$getprop_bin" ]; then
        for property in net.dns1 net.dns2 net.dns3 net.dns4; do
            address=$($getprop_bin "$property" 2>/dev/null || true)
            case $address in ''|*[!0123456789ABCDEFabcdef:.]*) continue ;; esac
            nameservers="$nameservers
nameserver $address"
        done
    fi
    if [ -z "$nameservers" ] && [ -n "${PREFIX-}" ] &&
       [ -f "$PREFIX/etc/resolv.conf" ] && [ -r "$PREFIX/etc/resolv.conf" ]; then
        source=$PREFIX/etc/resolv.conf
    fi
fi

if [ -n "$source" ]; then
    nameservers=$(filter_nameservers "$source")
else
    nameservers=$(printf '%s\n' "$nameservers" | filter_nameservers)
fi
[ -n "$nameservers" ] || {
    echo 'alpine-dns: no usable resolver found; pass a readable resolv.conf explicitly' >&2
    exit 1
}

umask 077
tmp=$root/etc/.resolv.conf.cove.$$
[ ! -e "$tmp" ] && [ ! -L "$tmp" ] || { echo 'alpine-dns: temporary path already exists' >&2; exit 1; }
[ ! -L "$root/etc/resolv.conf" ] || { echo 'alpine-dns: refusing to replace a resolver symlink' >&2; exit 1; }
[ ! -d "$root/etc/resolv.conf" ] || { echo 'alpine-dns: resolver destination is a directory' >&2; exit 1; }
trap 'rm -f "$tmp"' 0
trap 'rm -f "$tmp"; exit 129' HUP
trap 'rm -f "$tmp"; exit 130' INT
trap 'rm -f "$tmp"; exit 143' TERM
printf '%s\n' "$nameservers" | awk 'NF { print }' > "$tmp"
[ -s "$tmp" ] || { echo 'alpine-dns: resolver file has no usable nameservers' >&2; exit 1; }
mv -f "$tmp" "$root/etc/resolv.conf"
trap - 0 HUP INT TERM
