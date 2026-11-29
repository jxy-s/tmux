#!/bin/sh

# Run upstream regress scripts against a native Windows tmux.exe from Git
# Bash. Usage: win32-run.sh /path/to/tmux.exe [script.sh ...]
#
# Git Bash rewrites arguments that look like POSIX paths (anything with ':'
# or a leading '/') when it starts a native program, which mangles format
# strings like '#{s/#:/_/:@v}'; the two variables below turn that off (tmux
# itself reads MSYS-style paths such as /tmp). Each script runs in a job
# object (run-job.exe) with a time limit ($WIN32_RUN_TIMEOUT, default 300
# seconds); when it exits or the time runs out, everything it left running
# ends with the job (a failed script leaves its servers, panes and consoles
# behind). Scripts run $WIN32_RUN_JOBS at a time (default 6): starting a
# process is slow here and the machine is mostly idle waiting. Each prints
# "name: pass" or "name: fail (rc)", 124 for a timeout, with its time, as it
# finishes. At the end, sockets the run left in the socket directory are
# removed, unless a server answers on one. Use a copy of tmux.exe with
# conpty.dll, OpenConsole.exe and run-job.exe from its build directory
# beside it.

# One script, in the environment the parent set up (below).
if [ "$1" = --one ]; then
	script=$2
	case " $WIN32_RUN_FIFO " in
	*" $script "*) TEST_TMUX=$WIN32_RUN_WRAPPER ;;
	*) TEST_TMUX=$WIN32_RUN_EXE ;;
	esac
	export TEST_TMUX
	# Its ~120 idle panes run the default shell; with MSYS sh they exceed
	# the MSYS runtime's 128 consoles per user. A native shell does not
	# count, and the test does not depend on the shell (user ruling).
	if [ "$script" = format-nested-loop.sh ]; then
		SHELL=C:/Windows/System32/cmd.exe
		export SHELL
	fi
	t0=${EPOCHREALTIME/./}
	"$WIN32_RUN_JOB" "${WIN32_RUN_TIMEOUT:-300}" "$WIN32_RUN_SHELL" \
	    "$script" >"/tmp/win32-run-$script.log" 2>&1
	rc=$?
	t=$(( (${EPOCHREALTIME/./} - t0) / 100000 ))
	took="$((t / 10)).$((t % 10))s"
	if [ $rc -eq 0 ]; then
		echo "$script: pass ($took)"
	else
		echo "$script: fail ($rc) ($took)"
	fi
	exit 0
fi

[ -n "$1" ] || { echo "usage: $0 tmux.exe [script.sh ...]" >&2; exit 2; }
WIN32_RUN_EXE=$1
shift
dir=$(dirname "$WIN32_RUN_EXE")
WIN32_RUN_JOB=$dir/run-job.exe
[ -x "$WIN32_RUN_JOB" ] || { echo "$0: no $WIN32_RUN_JOB" >&2; exit 2; }
WIN32_RUN_SHELL=$(cygpath -m /usr/bin/sh.exe)

# Cygwin cannot give a native program a FIFO as a standard handle (it gets
# an invalid handle), and some scripts attach control clients through one.
# Those scripts run tmux.exe through a wrapper that execs it, putting a cat
# in between for a standard handle that is a named FIFO: tmux then gets a
# pipe, and end of file still follows the FIFO's writer. The wrapper costs
# a process start per call, so only scripts using mkfifo get it. Not named
# "tmux": Cygwin would take that for tmux.exe and overwrite it.
#
# It also sends a "set" whose arguments are not valid UTF-8 through
# source-file: a Windows command line is UTF-16, and the MSYS runtime turns
# the stray bytes into other characters.
WIN32_RUN_WRAPPER=$dir/tmux-wrapper
cat >"$WIN32_RUN_WRAPPER" <<EOF
#!/bin/bash
fifo()
{
	# A named FIFO is the only kind whose /proc fd link exists but fails
	# -e (pipes, files and devices pass it). Builtins only.
	[ -h /proc/\$\$/fd/\$1 ] && [ ! -e /proc/\$\$/fd/\$1 ]
}
invalid()
{
	# iconv only for an argument with a byte outside printable ASCII.
	local LC_ALL=C
	[[ \$* == *[!\ -~]* ]] &&
	    ! printf %s "\$*" | iconv -f UTF-8 -t UTF-8 >/dev/null 2>&1
}
globals=()
while [[ \$1 == -[Lf]?* ]]; do
	globals+=("\$1")
	shift
done
if [ "\$1" = set ] && invalid "\$@"; then
	q="'\\\\''"
	for arg; do
		arg=\${arg//\'/"\$q"}
		printf "'%s' " "\$arg"
	done | "$WIN32_RUN_EXE" "\${globals[@]}" source-file -
	exit
fi
set -- "\${globals[@]}" "\$@"
if fifo 0 && fifo 1; then
	exec "$WIN32_RUN_EXE" "\$@" < <(cat) > >(cat)
elif fifo 0; then
	exec "$WIN32_RUN_EXE" "\$@" < <(cat)
elif fifo 1; then
	exec "$WIN32_RUN_EXE" "\$@" > >(cat)
fi
exec "$WIN32_RUN_EXE" "\$@"
EOF
chmod +x "$WIN32_RUN_WRAPPER"

export WIN32_RUN_EXE WIN32_RUN_JOB WIN32_RUN_SHELL WIN32_RUN_WRAPPER
export MSYS_NO_PATHCONV=1
export MSYS2_ARG_CONV_EXCL='*'

# Some scripts run python3, which Git for Windows lacks; the Python
# launcher stands in. An exported function survives the scripts' own PATH.
python3()
{
	/c/Windows/py.exe -3 "$@"
}
export -f python3

self=$(cd "$(dirname "$0")" && pwd)/$(basename "$0")
cd "$(dirname "$0")" || exit 2
[ $# -gt 0 ] || set -- $(ls *.sh | grep -v '^win32-')
WIN32_RUN_FIFO=$(grep -l mkfifo "$@" 2>/dev/null | tr '\n' ' ')
export WIN32_RUN_FIFO

sockdir=$(cygpath -u "${TMUX_TMPDIR:-$LOCALAPPDATA}")
before=$(mktemp)
trap 'rm -f "$before"' 0
ls -d "$sockdir"/tmux-*/* 2>/dev/null | sort >"$before"

# Some scripts run alone, after the rest. format-nested-loop.sh opens about
# 120 panes running MSYS sh, near the MSYS runtime's limit of 128 consoles
# per user, and beside it other scripts' panes fail to start.
# format-render-contexts.sh polls with a fixed count of short waits, each
# starting several processes, which run out under parallel load.
alone=' format-nested-loop.sh format-render-contexts.sh '
parallel=$(mktemp)
trap 'rm -f "$before" "$parallel"' 0
for script in "$@"; do
	case "$alone" in
	*" $script "*) ;;
	*) echo "$script" ;;
	esac
done | xargs -r -P "${WIN32_RUN_JOBS:-6}" -n 1 sh "$self" --one |
    tee "$parallel"
for script in "$@"; do
	case "$alone" in
	*" $script "*) sh "$self" --one "$script" ;;
	esac
done

# A script that failed beside others runs once more alone, as upstream runs
# every script, and that result is printed after it: under parallel load
# some scripts' fixed waits run out (each process start is slow here).
if [ "${WIN32_RUN_JOBS:-6}" -gt 1 ]; then
	sed -n 's/^\([^:]*\.sh\): fail .*/\1/p' "$parallel" |
	    while read -r script; do
		sh "$self" --one "$script" | sed 's/$/ (rerun alone)/'
	done
fi

ls -d "$sockdir"/tmux-*/* 2>/dev/null | sort | comm -13 "$before" - |
    while read -r f; do
	case "$f" in
	*.lock)
		rm -f "$f"
		;;
	*)
		"$WIN32_RUN_EXE" -S"$f" list-sessions >/dev/null 2>&1 ||
		    rm -f "$f"
		;;
	esac
done
