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
 * BSD sockets over Winsock AF_UNIX: errno instead of WSAGetLastError,
 * registered fds, socketpair (descriptor passing is in win32-fdpass.c),
 * and getpeereid from the peer's process token.
 */

#define WIN32_SOCKET_INTERNAL

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"
#include "win32.h"

static void
socket_init(void)
{
	WSADATA	wsa;

	if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		abort();
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) __attribute__((used))
static void (*socket_init_p)(void) = socket_init;

/* AF_UNIX paths reach the file system, which wants backslashes. */
static const struct sockaddr *
socket_address(const struct sockaddr *sa, socklen_t len,
    struct sockaddr_un *copy)
{
	char		*cp, buf[sizeof copy->sun_path];
	const char	*path;

	if (sa->sa_family != AF_UNIX || len > (socklen_t)sizeof *copy)
		return (sa);
	memset(copy, 0, sizeof *copy);
	memcpy(copy, sa, len);
	path = win32_path(copy->sun_path, buf, sizeof buf);
	if (path != copy->sun_path)
		strlcpy(copy->sun_path, path, sizeof copy->sun_path);
	for (cp = copy->sun_path; *cp != '\0'; cp++) {
		if (*cp == '/')
			*cp = '\\';
	}
	return ((struct sockaddr *)copy);
}

/* Set errno for a failed bind or connect. */
static void
socket_set_errno(const struct sockaddr *sa)
{
	win32_set_errno_wsa();

	/* AF_UNIX reports a missing directory as unreachable. */
	if (sa->sa_family == AF_UNIX && errno == ENETUNREACH)
		errno = ENOENT;
}

static int
socket_create(int domain, int type, int protocol, DWORD flags)
{
	SOCKET	s;

	s = WSASocketW(domain, type, protocol, NULL, 0,
	    WSA_FLAG_NO_HANDLE_INHERIT|flags);
	if (s == INVALID_SOCKET) {
		win32_set_errno_wsa();
		return (-1);
	}
	return (win32_fd_socket(s));
}

/*
 * Sockets are overlapped handles: I/O on a synchronous handle is
 * serialized, so a thread blocked in recv would hold up another thread's
 * send on the same socket. Children never get sockets (win32-process.c
 * gives them pipes).
 */
int
win32_socket(int domain, int type, int protocol)
{
	return (socket_create(domain, type, protocol, WSA_FLAG_OVERLAPPED));
}

int
win32_accept(int fd, struct sockaddr *sa, socklen_t *len)
{
	SOCKET	s;

	s = accept((SOCKET)fd, sa, len);
	if (s == INVALID_SOCKET) {
		win32_set_errno_wsa();
		return (-1);
	}
	SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
	return (win32_fd_socket(s));
}

static int
socket_connect(int fd, const struct sockaddr *sa, socklen_t len)
{
	struct sockaddr_un	copy;

	if (connect((SOCKET)fd, socket_address(sa, len, &copy), len) != 0) {
		socket_set_errno(sa);
		return (-1);
	}
	return (0);
}

int
win32_connect(int fd, const struct sockaddr *sa, socklen_t len)
{
	if (win32_daemon_replaying()) {
		errno = ECONNREFUSED;
		return (-1);
	}
	return (socket_connect(fd, sa, len));
}

static int
socket_bind(int fd, const struct sockaddr *sa, socklen_t len,
    struct sockaddr_un *copy)
{
	if (bind((SOCKET)fd, socket_address(sa, len, copy), len) != 0) {
		socket_set_errno(sa);
		return (-1);
	}
	return (0);
}

/* The server socket this process bound, removed again at exit. */
static char				socket_bound[PATH_MAX];
static BY_HANDLE_FILE_INFORMATION	socket_bound_info;

/* The identity of the file at path (a socket is a reparse point). */
static int
socket_file_info(const char *path, BY_HANDLE_FILE_INFORMATION *info)
{
	HANDLE	h;
	BOOL	ok;

	h = CreateFileA(path, FILE_READ_ATTRIBUTES,
	    FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, NULL,
	    OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT|
	    FILE_FLAG_BACKUP_SEMANTICS, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return (0);
	ok = GetFileInformationByHandle(h, info);
	CloseHandle(h);
	return (ok);
}

/*
 * Remove the server socket on a clean exit. Upstream leaves it for the next
 * server to replace, relying on /tmp being emptied at boot; nothing empties
 * LOCALAPPDATA. It is removed only if it is still the file this process
 * created, so a server whose socket was replaced spares the new one. After
 * a crash the next server replaces it, as upstream.
 */
static void
socket_remove_bound(void)
{
	BY_HANDLE_FILE_INFORMATION	info;

	if (*socket_bound == '\0' || !socket_file_info(socket_bound, &info))
		return;
	if (info.dwVolumeSerialNumber ==
	    socket_bound_info.dwVolumeSerialNumber &&
	    info.nFileIndexHigh == socket_bound_info.nFileIndexHigh &&
	    info.nFileIndexLow == socket_bound_info.nFileIndexLow)
		DeleteFileA(socket_bound);
}

int
win32_bind(int fd, const struct sockaddr *sa, socklen_t len)
{
	struct sockaddr_un	copy;
	static int		registered;

	if (socket_bind(fd, sa, len, &copy) != 0)
		return (-1);
	if (sa->sa_family == AF_UNIX &&
	    socket_file_info(copy.sun_path, &socket_bound_info)) {
		strlcpy(socket_bound, copy.sun_path, sizeof socket_bound);
		if (!registered) {
			atexit(socket_remove_bound);
			registered = 1;
		}
	}
	return (0);
}

int
win32_listen(int fd, int backlog)
{
	if (listen((SOCKET)fd, backlog) != 0) {
		win32_set_errno_wsa();
		return (-1);
	}
	win32_daemon_listened();
	return (0);
}

int
win32_shutdown(int fd, int how)
{
	if (shutdown((SOCKET)fd, how) != 0) {
		win32_set_errno_wsa();
		return (-1);
	}
	return (0);
}

/*
 * Winsock has no socketpair. Connect two AF_UNIX stream sockets through a
 * listener on a private path that is removed straight away.
 */
static int
socket_pair(int domain, int type, int fds[2])
{
	static volatile LONG	 counter;
	struct sockaddr_un	 sa, copy;
	int			 listener = -1, saved;

	if (domain != AF_UNIX || type != SOCK_STREAM) {
		errno = EOPNOTSUPP;
		return (-1);
	}
	fds[0] = fds[1] = -1;

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if ((size_t)snprintf(sa.sun_path, sizeof sa.sun_path,
	    "%s/tmux-sp-%lu-%lu-%ld", win32_temp_dir(), GetCurrentProcessId(),
	    GetTickCount(), InterlockedIncrement(&counter)) >=
	    sizeof sa.sun_path) {
		errno = ENAMETOOLONG;
		return (-1);
	}

	if ((listener = win32_socket(AF_UNIX, SOCK_STREAM, 0)) == -1)
		goto fail;
	if (socket_bind(listener, (struct sockaddr *)&sa, sizeof sa,
	    &copy) != 0)
		goto fail;
	if (listen((SOCKET)listener, 1) != 0) {
		win32_set_errno_wsa();
		goto fail;
	}
	if ((fds[0] = win32_socket(AF_UNIX, SOCK_STREAM, 0)) == -1)
		goto fail;
	if (socket_connect(fds[0], (struct sockaddr *)&sa, sizeof sa) != 0)
		goto fail;
	if ((fds[1] = win32_accept(listener, NULL, NULL)) == -1)
		goto fail;
	close(listener);
	DeleteFileA(sa.sun_path);
	return (0);

fail:
	saved = errno;
	if (fds[0] != -1)
		close(fds[0]);
	if (listener != -1) {
		close(listener);
		DeleteFileA(sa.sun_path);
	}
	fds[0] = fds[1] = -1;
	errno = saved;
	return (-1);
}

/* A socketpair for win32/ code, not seen by server start by replay. */
int
win32_socketpair(int fds[2])
{
	return (socket_pair(AF_UNIX, SOCK_STREAM, fds));
}

/* Upstream's socketpair; server start by replay watches it. */
int
socketpair(int domain, int type, int protocol, int fds[2])
{
	if (win32_daemon_replaying())
		return (win32_daemon_socketpair(fds));
	if (socket_pair(domain, type, fds) != 0)
		return (-1);
	win32_daemon_pair(fds);
	return (0);
}

int
getpeereid(int fd, uid_t *uid, gid_t *gid)
{
	ULONG	pid = 0;
	DWORD	len;
	HANDLE	process, token;
	int	error;

	if (WSAIoctl((SOCKET)fd, SIO_AF_UNIX_GETPEERPID, NULL, 0, &pid,
	    sizeof pid, &len, NULL, NULL) != 0) {
		win32_set_errno_wsa();
		return (-1);
	}
	process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (process == NULL) {
		win32_set_errno_win();
		return (-1);
	}
	if (!OpenProcessToken(process, TOKEN_QUERY, &token)) {
		win32_set_errno_win();
		CloseHandle(process);
		return (-1);
	}
	error = win32_token_ids(token, uid, gid);
	CloseHandle(token);
	CloseHandle(process);
	return (error);
}
