set -eu
bb=$1
sh=$2
message=$3
cwd=$4
fail() { printf 'guest shell: %s\n' "$1" >&2; exit 1; }

[ "$(pwd -P)" = "$cwd" ] || fail 'wrong cwd'
IFS= read -r line < "$message" || fail 'cannot read marker'
[ "$line" = cove-shell-data ] || fail 'wrong marker'
printf discarded > /dev/null || fail 'cannot write /dev/null'
umask 077
(set -C; printf '%s\n' "$line" > source) || fail 'create source'
printf '%s\n' 'second line' >> source || fail 'append source'
"$bb" mv source result || fail 'external mv'
converted=$("$bb" cat result | "$bb" tr 'a-z' 'A-Z') || fail 'pipeline'
[ "$converted" = 'COVE-SHELL-DATA
SECOND LINE' ] || fail 'wrong pipeline output'

"$sh" -c 'exit 23' < "$message" &
child=$!
status=0
wait "$child" || status=$?
[ "$status" = 23 ] || fail "wait expected 23, got $status"
exit 37
