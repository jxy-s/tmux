#!/bin/sh

# Run upstream regress scripts on Unix, for the test workflow. Usage:
#   unix-regress.sh <tree> [script.sh ...]
# <tree> is a built checkout; its tmux runs its own regress/ scripts, every
# *.sh except win32-*.sh by default. Prints one "<script>: pass" or
# "<script>: fail (<status>)" line per script, the form win32-gate.py
# reads, and keeps each failure's sh -x trace in $LOGS (default
# <tree>/regress/logs). Runs UNIX_RUN_JOBS scripts at a time (default: the
# number of CPUs).

[ $# -ge 1 ] || { echo "usage: $0 tree [script ...]" >&2; exit 2; }
cd "$1/regress" || exit 2
shift
tmux=$(readlink -f ../tmux)
logs=${LOGS:-$PWD/logs}
mkdir -p "$logs" || exit 2
[ $# -eq 0 ] && set -- $(ls *.sh | grep -v '^win32-')

# The environment regress/Makefile gives each script.
printf '%s\n' "$@" | xargs -P "${UNIX_RUN_JOBS:-$(nproc)}" -I{} sh -c '
	env -i LC_CTYPE=C.UTF-8 SHELL=/bin/sh TEST_TMUX="$1" \
	    sh -x "$2" >"$3/$2.log" 2>&1
	rc=$?
	if [ $rc -eq 0 ]; then
		rm -f "$3/$2.log"
		echo "$2: pass"
	else
		echo "$2: fail ($rc)"
	fi' sh "$tmux" {} "$logs"
exit 0
