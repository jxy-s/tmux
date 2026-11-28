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
 * registered fds, socketpair, sendmsg/recvmsg without descriptor passing,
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
 * Sockets are synchronous handles unless asked otherwise: children may be
 * given them as standard handles and use ReadFile without an OVERLAPPED.
 */
int
win32_socket(int domain, int type, int protocol)
{
	return (socket_create(domain, type, protocol, 0));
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

int
win32_bind(int fd, const struct sockaddr *sa, socklen_t len)
{
	struct sockaddr_un	copy;

	if (bind((SOCKET)fd, socket_address(sa, len, &copy), len) != 0) {
		socket_set_errno(sa);
		return (-1);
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
 * listener on a private path that is removed straight away. With threaded
 * set, fds[1] (accepted, so taking the listener's flags) is an overlapped
 * handle: I/O on a synchronous handle is serialized, so a thread blocked in
 * recv on it would hold up another thread's send.
 */
static int
socket_pair(int domain, int type, int threaded, int fds[2])
{
	static volatile LONG	 counter;
	struct sockaddr_un	 sa;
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

	listener = socket_create(AF_UNIX, SOCK_STREAM, 0,
	    threaded ? WSA_FLAG_OVERLAPPED : 0);
	if (listener == -1)
		goto fail;
	if (win32_bind(listener, (struct sockaddr *)&sa, sizeof sa) != 0)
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

/* A socketpair for win32/ code, fds[1] used by threads. */
int
win32_socketpair(int fds[2])
{
	return (socket_pair(AF_UNIX, SOCK_STREAM, 1, fds));
}

/* Upstream's socketpair; server start by replay watches it. */
int
socketpair(int domain, int type, int protocol, int fds[2])
{
	if (win32_daemon_replaying())
		return (win32_daemon_socketpair(fds));
	if (socket_pair(domain, type, 0, fds) != 0)
		return (-1);
	win32_daemon_pair(fds);
	return (0);
}

/*
 * Descriptor passing (SCM_RIGHTS) does not exist on Windows; control data is
 * dropped on send and never returned on receive.
 */
ssize_t
sendmsg(int fd, const struct msghdr *msg, int flags)
{
	WSABUF	bufs[IOV_MAX];
	DWORD	sent;
	int	i;

	if (msg->msg_iovlen < 0 || msg->msg_iovlen > IOV_MAX) {
		errno = EINVAL;
		return (-1);
	}
	for (i = 0; i < msg->msg_iovlen; i++) {
		bufs[i].buf = msg->msg_iov[i].iov_base;
		bufs[i].len = (ULONG)msg->msg_iov[i].iov_len;
	}
	if (WSASend((SOCKET)fd, bufs, msg->msg_iovlen, &sent, 0, NULL,
	    NULL) != 0) {
		win32_set_errno_wsa();
		return (-1);
	}
	return (sent);
}

ssize_t
recvmsg(int fd, struct msghdr *msg, int flags)
{
	WSABUF	bufs[IOV_MAX];
	DWORD	received, wsaflags = 0;
	int	i;

	if (msg->msg_iovlen < 0 || msg->msg_iovlen > IOV_MAX) {
		errno = EINVAL;
		return (-1);
	}
	for (i = 0; i < msg->msg_iovlen; i++) {
		bufs[i].buf = msg->msg_iov[i].iov_base;
		bufs[i].len = (ULONG)msg->msg_iov[i].iov_len;
	}
	if (WSARecv((SOCKET)fd, bufs, msg->msg_iovlen, &received, &wsaflags,
	    NULL, NULL) != 0) {
		win32_set_errno_wsa();
		return (-1);
	}
	msg->msg_controllen = 0;
	msg->msg_flags = 0;
	return (received);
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
