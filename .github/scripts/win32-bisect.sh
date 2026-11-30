#!/bin/sh

# Find the first upstream commit that breaks the Windows stack, for the
# nightly workflow. Usage:
#   win32-bisect.sh <stack> <good> <bad> <step> <preset> [script.sh ...]
# <stack> is win32 before the sync, <good>..<bad> the upstream range taken
# (first parent only), <step> what failed: sync (the rebase), build, or
# regress (then the scripts that regressed). Each probe syncs <stack> onto
# the commit and repeats the step. Prints the first bad commit, or nothing
# if <bad> itself passes (the failure did not reproduce).

[ $# -ge 5 ] || { echo "usage: $0 stack good bad step preset [script ...]" >&2; exit 2; }
stack=$1 good=$2 bad=$3 step=$4 preset=$5
shift 5

log=${RUNNER_TEMP:-/tmp}/bisect.log
run=${RUNNER_TEMP:-/tmp}/bisect-run
: >"$log"

# 0 if the stack synced onto $1 passes the step, else 1.
probe()
{
	echo "probe $1" >>"$log"
	git checkout -q -f --detach "$stack" || exit 2
	if ! sh win32/stack.sh sync "$1" >>"$log" 2>&1; then
		git rebase --abort >/dev/null 2>&1
		return 1
	fi
	[ "$step" = sync ] && return 0
	cmake --build --preset "$preset" >>"$log" 2>&1 || return 1
	[ "$step" = build ] && return 0
	mkdir -p "$run"
	for f in tmux.exe conpty.dll OpenConsole.exe run-job.exe exec-native.exe; do
		cp "build/$preset/$f" "$run/" || return 1
	done
	sh regress/win32-run.sh "$run/tmux.exe" "$@" >"$run/out" 2>&1
	cat "$run/out" >>"$log"
	# The last line per script counts (a rerun alone).
	awk -F': ' '/\.sh: (pass|fail)/ { r[$1] = $2 } END {
		for (s in r) if (r[s] ~ /^fail/) bad = 1; exit bad }' "$run/out"
}

if [ "$step" != sync ]; then
	git checkout -q -f --detach "$stack" || exit 2
	cmake --preset "$preset" >>"$log" 2>&1 || exit 2
fi
probe "$bad" "$@" && exit 0

set -- $(git rev-list --first-parent --reverse "$good..$bad") "$@"
n=$(git rev-list --first-parent --count "$good..$bad")
commits=
i=0
while [ $i -lt "$n" ]; do
	commits="$commits $1"
	shift
	i=$((i + 1))
done

# Invariant: index lo passes (-1 is <good>), index hi fails.
lo=-1
hi=$((n - 1))
while [ $((hi - lo)) -gt 1 ]; do
	mid=$(((lo + hi) / 2))
	c=$(echo $commits | cut -d' ' -f$((mid + 1)))
	if probe "$c" "$@"; then
		lo=$mid
	else
		hi=$mid
	fi
done
echo $commits | cut -d' ' -f$((hi + 1))
