/*
 * Copyright (c) 2026 Johnny Shaw
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/*
 * Server start by replay. The one fork() left on Windows is in
 * proc_fork_and_daemon: socketpair, fork, the child daemonizes and becomes
 * the server. fork() here starts tmux.exe again, detached and out of the
 * caller's job, with the same command line plus TMUX_WIN32_DAEMON naming an
 * inherited socket (the socketpair's child end) and a ready event. The new
 * process replays main to the same fork(), where it gets 0 and that
 * socket. Before that point its connect() fails and flock() succeeds
 * without locking, so it takes the server-start path whatever the timing;
 * its socketpair() hands back the inherited socket.
 *
 * The server is not started by the client itself but by a relay, a third
 * tmux.exe that starts it and exits at once with its pid as exit code: the
 * double fork of a Unix daemon. Otherwise the client stays the server's
 * parent, and tools that end a process tree (Git for Windows' MSYS runtime
 * on kill or Ctrl+C) would take every pane with it.
 *
 * Upstream's lock (client.c) is held by the forked child until the server
 * socket exists. Here the parent keeps it: fork() waits until the child has
 * listened (or exited, or a timeout) before returning.
 */

#include <sys/types.h>
#include <sys/socket.h>

#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <userenv.h>

#include "tmux.h"
#include "win32.h"

#define DAEMON_ENV	"TMUX_WIN32_DAEMON"
#define DAEMON_WAIT_MS	10000

static int	daemon_replaying;
static SOCKET	daemon_socket = INVALID_SOCKET;
static HANDLE	daemon_ready;
static int	daemon_last_pair = -1;
static int	daemon_last_parent = -1;

static BOOL	daemon_create(HANDLE[3], PROCESS_INFORMATION *);

/* In the relay: start the server with the same handles and exit. */
static void
daemon_relay(unsigned long long s, unsigned long long ready,
    unsigned long long nul)
{
	PROCESS_INFORMATION	pi;
	HANDLE			list[3];
	wchar_t			value[64];

	list[0] = (HANDLE)(uintptr_t)s;
	list[1] = (HANDLE)(uintptr_t)ready;
	list[2] = (HANDLE)(uintptr_t)nul;
	swprintf(value, sizeof value / sizeof value[0], L"%llx,%llx", s, ready);
	SetEnvironmentVariableW(L"" DAEMON_ENV, value);
	if (!daemon_create(list, &pi))
		ExitProcess(0);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	ExitProcess(pi.dwProcessId);
}

static void
daemon_init(void)
{
	const char		*value;
	unsigned long long	 s, ready, nul;

	if ((value = getenv(DAEMON_ENV)) == NULL)
		return;
	if (sscanf(value, "relay:%llx,%llx,%llx", &s, &ready, &nul) == 3)
		daemon_relay(s, ready, nul);
	if (sscanf(value, "%llx,%llx", &s, &ready) == 2) {
		daemon_replaying = 1;
		daemon_socket = (SOCKET)s;
		daemon_ready = (HANDLE)(uintptr_t)ready;
	}
	unsetenv(DAEMON_ENV);
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) __attribute__((used))
static void (*daemon_init_p)(void) = daemon_init;

/* True in a replaying child that has not yet reached its fork(). */
int
win32_daemon_replaying(void)
{
	return (daemon_replaying);
}

/* socketpair() in a replaying child: a placeholder and the inherited end. */
int
win32_daemon_socketpair(int fds[2])
{
	if ((fds[0] = win32_socket(AF_UNIX, SOCK_STREAM, 0)) == -1)
		return (-1);
	if ((fds[1] = win32_fd_socket(daemon_socket)) == -1) {
		close(fds[0]);
		return (-1);
	}
	daemon_socket = INVALID_SOCKET;
	return (0);
}

/* Remember the child end of the last socketpair for fork(). */
void
win32_daemon_pair(int fds[2])
{
	daemon_last_parent = fds[0];
	daemon_last_pair = fds[1];
}

/* The server socket is listening: let the parent's fork() return. */
void
win32_daemon_listened(void)
{
	if (daemon_ready != NULL && !daemon_replaying) {
		SetEvent(daemon_ready);
		CloseHandle(daemon_ready);
		daemon_ready = NULL;
	}
}

static HANDLE
daemon_inheritable(HANDLE h)
{
	HANDLE	dup;

	if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &dup,
	    0, TRUE, DUPLICATE_SAME_ACCESS))
		return (NULL);
	return (dup);
}

/*
 * Start tmux.exe again with the same command line, detached, inheriting
 * only the handles in list (the last is NUL, for the standard handles).
 */
static BOOL
daemon_create(HANDLE list[3], PROCESS_INFORMATION *pi)
{
	STARTUPINFOEXW	 si;
	SIZE_T		 size = 0;
	wchar_t		*line;
	DWORD		 flags;
	BOOL		 ok;

	memset(&si, 0, sizeof si);
	si.StartupInfo.cb = sizeof si;
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput = list[2];
	si.StartupInfo.hStdOutput = list[2];
	si.StartupInfo.hStdError = list[2];
	InitializeProcThreadAttributeList(NULL, 1, 0, &size);
	if ((si.lpAttributeList = malloc(size)) == NULL)
		return (FALSE);
	InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
	UpdateProcThreadAttribute(si.lpAttributeList, 0,
	    PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, 3 * sizeof *list, NULL,
	    NULL);
	line = _wcsdup(GetCommandLineW());

	/* Out of the caller's job, so closing an SSH session spares it. */
	flags = DETACHED_PROCESS|CREATE_NEW_PROCESS_GROUP|
	    EXTENDED_STARTUPINFO_PRESENT|CREATE_BREAKAWAY_FROM_JOB;
	ok = CreateProcessW(NULL, line, NULL, NULL, TRUE, flags, NULL, NULL,
	    &si.StartupInfo, pi);
	if (!ok && GetLastError() == ERROR_ACCESS_DENIED) {
		flags &= ~CREATE_BREAKAWAY_FROM_JOB;
		ok = CreateProcessW(NULL, line, NULL, NULL, TRUE, flags, NULL,
		    NULL, &si.StartupInfo, pi);
	}
	free(line);
	DeleteProcThreadAttributeList(si.lpAttributeList);
	free(si.lpAttributeList);
	return (ok);
}

pid_t
fork(void)
{
	PROCESS_INFORMATION	 pi;
	SECURITY_ATTRIBUTES	 sa;
	HANDLE			 list[3], s, ready, nul, wait[2];
	char			 value[96];
	DWORD			 pid = 0;
	BOOL			 ok;

	if (daemon_replaying) {
		daemon_replaying = 0;
		return (0);
	}
	if (daemon_last_pair == -1 || !win32_fd_is_socket(daemon_last_pair)) {
		errno = ENOSYS;
		return (-1);
	}

	memset(&sa, 0, sizeof sa);
	sa.nLength = sizeof sa;
	sa.bInheritHandle = TRUE;
	s = daemon_inheritable((HANDLE)(SOCKET)daemon_last_pair);
	ready = CreateEventW(&sa, TRUE, FALSE, NULL);
	nul = CreateFileW(L"NUL", GENERIC_READ|GENERIC_WRITE,
	    FILE_SHARE_READ|FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
	if (s == NULL || ready == NULL || nul == INVALID_HANDLE_VALUE) {
		win32_set_errno_win();
		goto fail;
	}
	list[0] = s;
	list[1] = ready;
	list[2] = nul;

	snprintf(value, sizeof value, "relay:%llx,%llx,%llx",
	    (unsigned long long)(uintptr_t)s,
	    (unsigned long long)(uintptr_t)ready,
	    (unsigned long long)(uintptr_t)nul);
	setenv(DAEMON_ENV, value, 1);
	ok = daemon_create(list, &pi);
	if (!ok)
		win32_set_errno_win();
	unsetenv(DAEMON_ENV);
	if (!ok)
		goto fail;
	if (WaitForSingleObject(pi.hProcess, DAEMON_WAIT_MS) == WAIT_OBJECT_0)
		GetExitCodeProcess(pi.hProcess, &pid);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	if (pid == 0 || pid == STILL_ACTIVE) {
		errno = ECHILD;
		goto fail;
	}

	win32_fdpass_peer(daemon_last_parent, pid);
	wait[0] = ready;
	wait[1] = OpenProcess(SYNCHRONIZE, FALSE, pid);
	if (wait[1] != NULL) {
		WaitForMultipleObjects(2, wait, FALSE, DAEMON_WAIT_MS);
		CloseHandle(wait[1]);
	} else
		WaitForSingleObject(ready, DAEMON_WAIT_MS);

	CloseHandle(s);
	CloseHandle(ready);
	CloseHandle(nul);
	return (pid);

fail:
	if (s != NULL)
		CloseHandle(s);
	if (ready != NULL)
		CloseHandle(ready);
	if (nul != INVALID_HANDLE_VALUE)
		CloseHandle(nul);
	return (-1);
}

/*
 * The process is already detached, without a console, on NUL. It always
 * leaves the client's directory: Windows will not delete a directory that
 * is a process's current directory, and the server would hold it for its
 * whole life (panes and jobs are given their directories explicitly). The
 * directory is kept as a virtual one for relative paths and getcwd, so the
 * server behaves as if it had stayed (logs from -v land there, for one).
 */
int
daemon(int nochdir, int noclose)
{
	wchar_t	path[MAX_PATH];
	DWORD	size = MAX_PATH;
	HANDLE	token;

	if (!nochdir)
		chdir("/");
	win32_path_keep_cwd();
	/*
	 * Started in a new process group, this process ignores Ctrl+C, and
	 * its children inherit that: a pane would never see the Ctrl+C its
	 * console raises. Upstream's children start with default signals.
	 */
	SetConsoleCtrlHandler(NULL, FALSE);
	if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
		if (GetUserProfileDirectoryW(token, path, &size))
			_wchdir(path);
		CloseHandle(token);
	}
	return (0);
}
