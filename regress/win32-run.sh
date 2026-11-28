#!/bin/sh

# Run upstream regress scripts against a native Windows tmux.exe from Git
# Bash. Usage: win32-run.sh /path/to/tmux.exe [script.sh ...]
#
# Git Bash rewrites arguments that look like POSIX paths (anything with ':'
# or a leading '/') when it starts a native program, which mangles format
# strings like '#{s/#:/_/:@v}'; the two variables below turn that off (tmux
# itself reads MSYS-style paths such as /tmp). Each script runs with a time
# limit ($WIN32_RUN_TIMEOUT, default 300 seconds) and prints "name: pass" or
# "name: fail (rc)"; a script still running 10 seconds after its limit is
# killed, as SIGTERM does not stop a shell waiting for a native program.
# Afterwards any process still running that exact executable is stopped: a
# script that times out leaves its servers behind. Sockets the script left
# in the socket directory are then removed, unless a server answers on one.
# Use a copy of tmux.exe that nothing else runs, with the conpty.dll and
# OpenConsole.exe from its build directory beside it; that OpenConsole.exe
# is stopped along with it.

[ -n "$1" ] || { echo "usage: $0 tmux.exe [script.sh ...]" >&2; exit 2; }
TMUX_EXE=$1
shift

# Cygwin cannot give a native program a FIFO as a standard handle (it gets
# an invalid handle), and many scripts attach control clients through one.
# Scripts therefore run tmux.exe through a wrapper that execs it, putting a
# cat in between only for a standard handle that is a named FIFO: tmux
# then gets a pipe, and end of file still follows the FIFO's writer.
# Not "tmux": Cygwin would take that for tmux.exe and overwrite it.
TEST_TMUX="$(dirname "$TMUX_EXE")/tmux-wrapper"
cat >"$TEST_TMUX" <<EOF
#!/bin/bash
fifo()
{
	# A named FIFO is the only kind whose /proc fd link exists but fails
	# -e (pipes, files and devices pass it). Builtins only: each process
	# a script starts costs tens of milliseconds here.
	[ -h /proc/\$\$/fd/\$1 ] && [ ! -e /proc/\$\$/fd/\$1 ]
}
if fifo 0 && fifo 1; then
	exec "$TMUX_EXE" "\$@" < <(cat) > >(cat)
elif fifo 0; then
	exec "$TMUX_EXE" "\$@" < <(cat)
elif fifo 1; then
	exec "$TMUX_EXE" "\$@" > >(cat)
fi
exec "$TMUX_EXE" "\$@"
EOF
chmod +x "$TEST_TMUX"
export TEST_TMUX
export MSYS_NO_PATHCONV=1
export MSYS2_ARG_CONV_EXCL='*'

# Some scripts run python3, which Git for Windows lacks; the Python
# launcher stands in. An exported function survives the scripts' own PATH.
python3()
{
	/c/Windows/py.exe -3 "$@"
}
export -f python3

exe=$(cygpath -w "$TMUX_EXE")
console=$(cygpath -w "$(dirname "$TMUX_EXE")/OpenConsole.exe")
cleanup()
{
	powershell -NoProfile -Command "Get-CimInstance Win32_Process |
	    Where-Object { \$_.ExecutablePath -eq '$exe' -or
	    \$_.ExecutablePath -eq '$console' } |
	    ForEach-Object { Stop-Process -Id \$_.ProcessId -Force }" \
	    >/dev/null 2>&1
}

sockdir=$(cygpath -u "${TMUX_TMPDIR:-$LOCALAPPDATA}")
sockets()
{
	ls -d "$sockdir"/tmux-*/* 2>/dev/null | sort
}
remove_sockets()
{
	sockets | comm -13 "$1" - | while read -r f; do
		case "$f" in
		*.lock)
			rm -f "$f"
			;;
		*)
			"$TEST_TMUX" -S"$f" list-sessions >/dev/null 2>&1 ||
			    rm -f "$f"
			;;
		esac
	done
}
before=$(mktemp)
trap 'rm -f "$before"' 0

cd "$(dirname "$0")" || exit 2
[ $# -gt 0 ] || set -- $(ls *.sh | grep -v '^win32-')

# Elapsed tenths of a second since $1 (an $EPOCHREALTIME without the dot),
# as "N.Ns". Bash arithmetic: no process.
since()
{
	t=$(( (${EPOCHREALTIME/./} - $1) / 100000 ))
	echo "$((t / 10)).$((t % 10))s"
}

for script in "$@"; do
	t0=${EPOCHREALTIME/./}
	sockets >"$before"
	t1=${EPOCHREALTIME/./}
	timeout -k 10 "${WIN32_RUN_TIMEOUT:-300}" sh "$script" \
	    >"/tmp/win32-run-$script.log" 2>&1
	rc=$?
	ran=$(since $t1)
	cleanup
	remove_sockets "$before"
	took="$ran, runner $(since $t0)"
	if [ $rc -eq 0 ]; then
		echo "$script: pass ($took)"
	else
		echo "$script: fail ($rc) ($took)"
	fi
done
