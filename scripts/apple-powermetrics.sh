#!/bin/sh
# Only Apple's fixed system binary runs as root; this writer and the game do not.
set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH
LC_ALL=C
export LC_ALL
umask 077
if [ "$(/usr/bin/id -u)" = 0 ]; then
	echo "Run this collector as your normal user, never with sudo." >&2
	exit 1
fi
if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
	echo "Usage: sh scripts/apple-powermetrics.sh NEW_ABSOLUTE_DIRECTORY [sample-count]" >&2
	exit 1
fi
directory=$1
case "$directory" in /*) ;; *) echo "Directory must be absolute." >&2; exit 1 ;; esac
count=${2:-0}
case "$count" in ''|*[!0-9]*) echo "Invalid sample count." >&2; exit 1 ;; esac
[ "${#count}" -le 6 ] || exit 1
# Exclusive private directory: never overwrite another collector's files.
/bin/mkdir -m 700 "$directory"
child=
watchdog=
cleanup() {
	[ -z "$child" ] || /bin/kill "$child" 2>/dev/null || :
	[ -z "$watchdog" ] || /bin/kill "$watchdog" 2>/dev/null || :
	/bin/rm -f "$directory/raw" "$directory/pending"
}
trap cleanup EXIT
trap 'exit 1' INT TERM HUP
help=$(/usr/bin/powermetrics --help 2>&1)
if ! printf '%s\n' "$help" | /usr/bin/grep -q 'gpu_power.*gpu power and frequency info'; then
	echo "Installed powermetrics does not advertise gpu_power." >&2
	exit 1
fi
echo "Opt-in collector: sudo -n /usr/bin/powermetrics; snapshot: $directory/snapshot" >&2
samples=0
while :; do
	timestamp=$(/bin/date +%s)
	status=ok
	# Bound both output and elapsed time. sudo -n cannot request a password.
	(ulimit -f 128; exec /usr/bin/sudo -n /usr/bin/powermetrics --samplers gpu_power --format text -n 1 -i 1000) >"$directory/raw" 2>&1 &
	child=$!
	(/bin/sleep 8; /bin/kill -TERM "$child" 2>/dev/null || :) &
	watchdog=$!
	wait "$child" || status=failed
	child=
	/bin/kill "$watchdog" 2>/dev/null || :
	wait "$watchdog" 2>/dev/null || :
	watchdog=
	if [ "$status" != ok ]; then
		if /usr/bin/grep -Eq 'password is required|not allowed|not in the sudoers' "$directory/raw"; then status=denied; fi
		/bin/cat "$directory/raw" >&2
	fi
	{
		printf 'D3PT_POWERMETRICS_V1\ntimestamp=%s\nstatus=%s\n' "$timestamp" "$status"
		/bin/cat "$directory/raw"
		printf '\nD3PT_END\n'
	} >"$directory/pending"
	/bin/mv -f "$directory/pending" "$directory/snapshot"
	[ "$status" = ok ] || exit 1
	samples=$((samples + 1))
	[ "$count" -eq 0 ] || [ "$samples" -lt "$count" ] || break
done
