#!/bin/sh

# Run upstream regress scripts against a native Windows tmux.exe from Git
# Bash. Usage: win32-run.sh /path/to/tmux.exe [script.sh ...]
#
# Git Bash rewrites arguments that look like POSIX paths (anything with ':'
# or a leading '/') when it starts a native program, which mangles format
# strings like '#{s/#:/_/:@v}'; the two variables below turn that off (tmux
# itself reads MSYS-style paths such as /tmp). Each script runs in a job
# object (run-job.exe) with a time limit ($WIN32_RUN_TIMEOUT, default 600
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
	# Their Python attaches clients to a Unix PTY; this puts them on ConPTY.
	case "$script" in
	image-*.sh|side-status-image.sh)
		TEST_TMUX=$(cygpath -m "$TEST_TMUX")
		python3()
		{
			"$WIN32_RUN_WINPYTHON" -B "$WIN32_RUN_IMAGE" "$@"
		}
		export -f python3
		;;
	esac
	t0=${EPOCHREALTIME/./}
	"$WIN32_RUN_JOB" "${WIN32_RUN_TIMEOUT:-600}" "$WIN32_RUN_SHELL" \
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
# MSYS form: an MSYS2 python3 does not take C:/... as absolute.
WIN32_RUN_EXE=$(cygpath -u "$1")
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

WIN32_RUN_IMAGE=$(cygpath -am "$(dirname "$0")/win32-image.py")
export WIN32_RUN_IMAGE
export WIN32_RUN_EXE WIN32_RUN_JOB WIN32_RUN_SHELL WIN32_RUN_WRAPPER
export MSYS_NO_PATHCONV=1
export MSYS2_ARG_CONV_EXCL='*'

# A UTF-8 locale, as a Unix login has: some scripts count characters with
# wc -m and MSYS's C locale counts bytes.
: "${LANG:=C.UTF-8}"
export LANG
# And a SHELL, which panes run commands with: unset, tmux falls back to
# PowerShell. A non-login bash (CI's) does not export it.
: "${SHELL:=/usr/bin/sh}"
export SHELL
# But MSYS's grep fails to match a character beyond U+FFFF in a UTF-8
# locale (Cygwin's wchar_t is 16 bits); the scripts match literal text,
# which the C locale matches byte for byte.
grep()
{
	LC_ALL=C command grep "$@"
}
export -f grep

# Git's mounts are noacl, so chmod does not change who may write a
# directory. For an octal mode on a directory, mirror the owner's write bit
# in its ACL: without it, deny creating files and subdirectories.
chmod()
{
	command chmod "$@" || return
	case "$1" in
	[0-7][0-7][0-7]|[0-7][0-7][0-7][0-7]) ;;
	*) return 0 ;;
	esac
	owner=$(( ($1 / 100) % 10 ))
	shift
	for path in "$@"; do
		[ -d "$path" ] || continue
		w=$(cygpath -w "$path")
		if [ $((owner & 2)) -eq 0 ]; then
			/c/Windows/System32/icacls.exe "$w" /deny "$USERNAME:(WD,AD)" >/dev/null
		else
			/c/Windows/System32/icacls.exe "$w" /remove:d "$USERNAME" >/dev/null
		fi
	done
	return 0
}
export -f chmod

# Some scripts run python3, which Git for Windows lacks. Many need a POSIX
# one (fcntl, pty, /tmp paths): $WIN32_RUN_PYTHON may name an MSYS2
# python3.exe, run through exec-native (started directly by Git's runtime
# it would inherit Git's mount table). Otherwise the Windows Python
# launcher stands in. An exported function survives the scripts' own PATH;
# "exec python3" in a pane skips functions, so it is a script on PATH too.
# Scripts that put a client on a Windows console need a Windows Python of
# tmux.exe's architecture: $WIN32_RUN_WINPYTHON, or the launcher's.
if [ -z "$WIN32_RUN_WINPYTHON" ]; then
	WIN32_RUN_WINPYTHON=$(/c/Windows/py.exe -3 -c \
	    'import sys; print(sys.executable)' 2>/dev/null | tr -d '\r')
fi
[ -z "$WIN32_RUN_WINPYTHON" ] ||
    WIN32_RUN_WINPYTHON=$(cygpath -u "$WIN32_RUN_WINPYTHON")
export WIN32_RUN_WINPYTHON
WIN32_RUN_BIN=$dir/bin
export WIN32_RUN_BIN
mkdir -p "$WIN32_RUN_BIN"
if [ -n "$WIN32_RUN_PYTHON" ]; then
	# Its own bin first: a program it forks from Git's tree belongs to the
	# other installation, and the fork/exec handshake never completes.
	cat >"$WIN32_RUN_BIN/python3" <<EOF
#!/bin/sh
PATH="$(dirname "$(cygpath -u "$WIN32_RUN_PYTHON")"):\$PATH"
exec "$dir/exec-native.exe" "$WIN32_RUN_PYTHON" "\$@"
EOF
else
	cat >"$WIN32_RUN_BIN/python3" <<EOF
#!/bin/sh
exec /c/Windows/py.exe -3 "\$@"
EOF
fi
chmod +x "$WIN32_RUN_BIN/python3"
PATH=$WIN32_RUN_BIN:$PATH
python3()
{
	"$WIN32_RUN_BIN/python3" "$@"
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
