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
 * tmux's int fds span two namespaces: a socket fd is the Winsock SOCKET
 * value itself (so libevent can watch it), anything else is a CRT fd. A
 * registry of live socket values tells them apart, and the fd calls here
 * dispatch on it. Neither side may hand out a value the other has live:
 * sockets are re-created and CRT fds re-numbered until they differ.
 */

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"
#include "win32.h"

#define FD_TABLE_SIZE	4096

struct fd_entry {
	SOCKET	value;
	int	nonblock;
};

static struct fd_entry	 fd_table[FD_TABLE_SIZE];
static SRWLOCK		 fd_lock = SRWLOCK_INIT;

static struct fd_entry *
fd_find(SOCKET s)
{
	u_int	i, start;

	if (s == INVALID_SOCKET || s == 0)
		return (NULL);
	start = (u_int)((s >> 2) % FD_TABLE_SIZE);
	for (i = 0; i < FD_TABLE_SIZE; i++) {
		struct fd_entry *fe = &fd_table[(start + i) % FD_TABLE_SIZE];
		if (fe->value == s)
			return (fe);
		if (fe->value == 0)
			return (NULL);
	}
	return (NULL);
}

static int
fd_add(SOCKET s)
{
	u_int	i, start;

	start = (u_int)((s >> 2) % FD_TABLE_SIZE);
	for (i = 0; i < FD_TABLE_SIZE; i++) {
		struct fd_entry *fe = &fd_table[(start + i) % FD_TABLE_SIZE];
		if (fe->value == 0 || fe->value == INVALID_SOCKET) {
			fe->value = s;
			fe->nonblock = 0;
			return (0);
		}
	}
	return (-1);
}

/* Remove by marking a tombstone, so later probes keep going. */
static void
fd_remove(SOCKET s)
{
	struct fd_entry	*fe;

	if ((fe = fd_find(s)) != NULL) {
		fe->value = INVALID_SOCKET;
	}
}

int
win32_fd_is_socket(int fd)
{
	int	found;

	if (fd < 0)
		return (0);
	AcquireSRWLockShared(&fd_lock);
	found = (fd_find((SOCKET)fd) != NULL);
	ReleaseSRWLockShared(&fd_lock);
	return (found);
}

/*
 * The static CRT's count of allocated lowio slots. _get_osfhandle treats a
 * number at or above it as an invalid parameter (an assertion in debug
 * builds), so check the bound first instead of probing.
 */
extern int	_nhandle;

static int
crt_fd_valid(int fd)
{
	if (fd < 0 || fd >= _nhandle) {
		errno = EBADF;
		return (0);
	}
	return (1);
}

static int
crt_fd_open(SOCKET s)
{
	intptr_t	h;

	if (s > INT_MAX)
		return (1);
	if ((int)s >= _nhandle)
		return (0);
	h = _get_osfhandle((int)s);
	return (h != -1);
}

/*
 * Register a new socket as an fd. A value that collides with a live CRT fd
 * (or does not fit an int) is set aside and replaced by a duplicate until
 * one is usable; the set-aside sockets are closed afterwards.
 */
int
win32_fd_socket(SOCKET s)
{
	SOCKET			held[16];
	u_int			nheld = 0, i;
	WSAPROTOCOL_INFOW	info;
	int			fd = -1;

	if (s == INVALID_SOCKET)
		return (-1);
	AcquireSRWLockExclusive(&fd_lock);
	while (crt_fd_open(s) && nheld < nitems(held)) {
		held[nheld++] = s;
		if (WSADuplicateSocketW(s, GetCurrentProcessId(), &info) != 0)
			break;
		s = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO,
		    FROM_PROTOCOL_INFO, &info, 0, WSA_FLAG_NO_HANDLE_INHERIT);
		if (s == INVALID_SOCKET)
			break;
	}
	if (s != INVALID_SOCKET && !crt_fd_open(s) && fd_add(s) == 0)
		fd = (int)s;
	else if (s != INVALID_SOCKET)
		closesocket(s);
	ReleaseSRWLockExclusive(&fd_lock);
	for (i = 0; i < nheld; i++) {
		if (held[i] != s)
			closesocket(held[i]);
	}
	if (fd == -1)
		errno = EMFILE;
	return (fd);
}

/*
 * Make a new CRT fd safe to use: if its number is a live socket value,
 * renumber it with _dup until it is not.
 */
int
win32_fd_crt(int fd)
{
	int	held[16], nheld = 0, i, new;

	if (fd < 0)
		return (fd);
	while (win32_fd_is_socket(fd) && nheld < (int)nitems(held)) {
		held[nheld++] = fd;
		if ((new = _dup(fd)) == -1)
			break;
		fd = new;
	}
	for (i = 0; i < nheld; i++) {
		if (held[i] != fd)
			_close(held[i]);
	}
	if (win32_fd_is_socket(fd)) {
		_close(fd);
		errno = EMFILE;
		return (-1);
	}
	return (fd);
}

int
win32_fd_nonblocking(int fd)
{
	struct fd_entry	*fe;
	int		 nonblock = 0;

	AcquireSRWLockShared(&fd_lock);
	if ((fe = fd_find((SOCKET)fd)) != NULL)
		nonblock = fe->nonblock;
	ReleaseSRWLockShared(&fd_lock);
	return (nonblock);
}

static int
fd_set_nonblocking(int fd, int nonblock)
{
	struct fd_entry	*fe;
	u_long		 arg = nonblock;

	if (ioctlsocket((SOCKET)fd, FIONBIO, &arg) != 0) {
		win32_set_errno_wsa();
		return (-1);
	}
	AcquireSRWLockExclusive(&fd_lock);
	if ((fe = fd_find((SOCKET)fd)) != NULL)
		fe->nonblock = nonblock;
	ReleaseSRWLockExclusive(&fd_lock);
	return (0);
}

ssize_t
read(int fd, void *buf, size_t len)
{
	int	n;

	if (win32_fd_is_socket(fd)) {
		if (len > INT_MAX)
			len = INT_MAX;
		n = recv((SOCKET)fd, buf, (int)len, 0);
		if (n == SOCKET_ERROR) {
			win32_set_errno_wsa();
			return (-1);
		}
		return (n);
	}
	if (!crt_fd_valid(fd))
		return (-1);
	if (len > UINT_MAX)
		len = UINT_MAX;
	return (_read(fd, buf, (u_int)len));
}

ssize_t
write(int fd, const void *buf, size_t len)
{
	int	n;

	if (win32_fd_is_socket(fd)) {
		if (len > INT_MAX)
			len = INT_MAX;
		n = send((SOCKET)fd, buf, (int)len, 0);
		if (n == SOCKET_ERROR) {
			win32_set_errno_wsa();
			return (-1);
		}
		return (n);
	}
	if (!crt_fd_valid(fd))
		return (-1);
	if (len > UINT_MAX)
		len = UINT_MAX;
	return (_write(fd, buf, (u_int)len));
}

int
close(int fd)
{
	if (win32_fd_is_socket(fd)) {
		if (win32_pty_is(fd))
			win32_pty_close(fd);
		win32_fdpass_close(fd);
		win32_tty_close(fd);
		/* The number may be reused by any socket. */
		win32_bridge_unlazy(fd);
		AcquireSRWLockExclusive(&fd_lock);
		fd_remove((SOCKET)fd);
		ReleaseSRWLockExclusive(&fd_lock);
		if (closesocket((SOCKET)fd) != 0) {
			win32_set_errno_wsa();
			return (-1);
		}
		return (0);
	}
	if (!crt_fd_valid(fd))
		return (-1);
	win32_bridge_close(fd);
	return (_close(fd));
}

int
dup(int fd)
{
	if (win32_fd_is_socket(fd)) {
		errno = EOPNOTSUPP;
		return (-1);
	}
	if (!crt_fd_valid(fd))
		return (-1);
	return (win32_fd_crt(_dup(fd)));
}

int
dup2(int oldfd, int newfd)
{
	if (win32_fd_is_socket(oldfd) || win32_fd_is_socket(newfd)) {
		errno = EOPNOTSUPP;
		return (-1);
	}
	if (_dup2(oldfd, newfd) != 0)
		return (-1);
	return (newfd);
}

static HANDLE
fd_handle(int fd)
{
	if (win32_fd_is_socket(fd))
		return ((HANDLE)(SOCKET)fd);
	if (!crt_fd_valid(fd))
		return (INVALID_HANDLE_VALUE);
	return ((HANDLE)_get_osfhandle(fd));
}

int
fcntl(int fd, int cmd, ...)
{
	va_list	ap;
	int	arg = 0;
	DWORD	flags;
	HANDLE	h;

	va_start(ap, cmd);
	if (cmd == F_SETFD || cmd == F_SETFL)
		arg = va_arg(ap, int);
	va_end(ap);

	h = fd_handle(fd);
	if (h == INVALID_HANDLE_VALUE) {
		errno = EBADF;
		return (-1);
	}
	switch (cmd) {
	case F_GETFD:
		if (!GetHandleInformation(h, &flags)) {
			errno = EBADF;
			return (-1);
		}
		return ((flags & HANDLE_FLAG_INHERIT) ? 0 : FD_CLOEXEC);
	case F_SETFD:
		flags = (arg & FD_CLOEXEC) ? 0 : HANDLE_FLAG_INHERIT;
		if (!SetHandleInformation(h, HANDLE_FLAG_INHERIT, flags)) {
			errno = EBADF;
			return (-1);
		}
		return (0);
	case F_GETFL:
		if (win32_fd_is_socket(fd) && win32_fd_nonblocking(fd))
			return (O_RDWR|O_NONBLOCK);
		return (O_RDWR);
	case F_SETFL:
		if (win32_fd_is_socket(fd))
			return (fd_set_nonblocking(fd, !!(arg & O_NONBLOCK)));
		return (0);
	}
	errno = EINVAL;
	return (-1);
}

int
ioctl(int fd, unsigned long request, ...)
{
	va_list	 ap;
	void	*arg;
	u_long	 n;

	va_start(ap, request);
	arg = va_arg(ap, void *);
	va_end(ap);

	if (request == TIOCSWINSZ && win32_pty_is(fd))
		return (win32_pty_resize(fd, arg));
	if (request == TIOCGWINSZ)
		return (win32_tty_winsize(fd, arg));
	if (request == FIONREAD && win32_fd_is_socket(fd)) {
		if (ioctlsocket((SOCKET)fd, FIONREAD, &n) != 0) {
			win32_set_errno_wsa();
			return (-1);
		}
		*(int *)arg = (int)n;
		return (0);
	}
	errno = ENOTTY;
	return (-1);
}

/* A CRT fd can only be polled for input, through its bridge. */
int
poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
	struct pollfd	*pfds;
	nfds_t		 i;
	int		 n, fd;

	pfds = xcalloc(nfds + 1, sizeof *pfds);
	for (i = 0; i < nfds; i++) {
		pfds[i] = fds[i];
		if (fds[i].fd == INVALID_SOCKET ||
		    win32_fd_is_socket((int)fds[i].fd))
			continue;
		if (fds[i].events & ~POLLIN) {
			free(pfds);
			errno = ENOTSOCK;
			return (-1);
		}
		if ((fd = win32_bridge_input((int)fds[i].fd)) == -1) {
			free(pfds);
			return (-1);
		}
		pfds[i].fd = (SOCKET)fd;
	}
	n = WSAPoll(pfds, (ULONG)nfds, timeout);
	if (n == SOCKET_ERROR) {
		win32_set_errno_wsa();
		free(pfds);
		return (-1);
	}
	for (i = 0; i < nfds; i++)
		fds[i].revents = pfds[i].revents;
	free(pfds);
	return (n);
}

int
flock(int fd, int operation)
{
	OVERLAPPED	ov;
	HANDLE		h;
	DWORD		flags = 0;

	if ((h = fd_handle(fd)) == INVALID_HANDLE_VALUE) {
		errno = EBADF;
		return (-1);
	}
	if (win32_daemon_replaying())
		return (0);
	memset(&ov, 0, sizeof ov);
	if (operation & LOCK_UN) {
		if (!UnlockFileEx(h, 0, MAXDWORD, MAXDWORD, &ov)) {
			win32_set_errno_win();
			return (-1);
		}
		return (0);
	}
	if (operation & LOCK_EX)
		flags |= LOCKFILE_EXCLUSIVE_LOCK;
	if (operation & LOCK_NB)
		flags |= LOCKFILE_FAIL_IMMEDIATELY;
	if (!LockFileEx(h, flags, 0, MAXDWORD, MAXDWORD, &ov)) {
		if (GetLastError() == ERROR_LOCK_VIOLATION ||
		    GetLastError() == ERROR_IO_PENDING)
			errno = EAGAIN;
		else
			win32_set_errno_win();
		return (-1);
	}
	return (0);
}
