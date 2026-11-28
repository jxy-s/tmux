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

/* Win32 and Winsock error codes as errno values. */

#include <sys/types.h>

#include <errno.h>

#include "tmux.h"
#include "win32.h"

int
win32_errno_from_win(DWORD error)
{
	switch (error) {
	case ERROR_FILE_NOT_FOUND:
	case ERROR_PATH_NOT_FOUND:
	case ERROR_INVALID_DRIVE:
	case ERROR_BAD_NETPATH:
	case ERROR_BAD_PATHNAME:
	case ERROR_DIRECTORY:
		return (ENOENT);
	case ERROR_ACCESS_DENIED:
	case ERROR_SHARING_VIOLATION:
	case ERROR_LOCK_VIOLATION:
	case ERROR_PRIVILEGE_NOT_HELD:
		return (EACCES);
	case ERROR_ALREADY_EXISTS:
	case ERROR_FILE_EXISTS:
		return (EEXIST);
	case ERROR_INVALID_HANDLE:
		return (EBADF);
	case ERROR_NOT_ENOUGH_MEMORY:
	case ERROR_OUTOFMEMORY:
		return (ENOMEM);
	case ERROR_TOO_MANY_OPEN_FILES:
		return (EMFILE);
	case ERROR_FILENAME_EXCED_RANGE:
		return (ENAMETOOLONG);
	case ERROR_DIR_NOT_EMPTY:
		return (ENOTEMPTY);
	case ERROR_BROKEN_PIPE:
	case ERROR_NO_DATA:
		return (EPIPE);
	case ERROR_NOT_SUPPORTED:
		return (EOPNOTSUPP);
	case ERROR_INVALID_PARAMETER:
	case ERROR_INVALID_NAME:
		return (EINVAL);
	case ERROR_DISK_FULL:
		return (ENOSPC);
	case ERROR_OPERATION_ABORTED:
		return (EINTR);
	}
	return (EIO);
}

void
win32_set_errno_win(void)
{
	errno = win32_errno_from_win(GetLastError());
}

void
win32_set_errno_wsa(void)
{
	int	error = WSAGetLastError();

	switch (error) {
	case WSAEWOULDBLOCK:
	case WSAEINPROGRESS:
	case WSAEALREADY:
		errno = EAGAIN;
		break;
	case WSAEINTR:
		errno = EINTR;
		break;
	case WSAEBADF:
	case WSAENOTSOCK:
		errno = EBADF;
		break;
	case WSAEACCES:
		errno = EACCES;
		break;
	case WSAEFAULT:
		errno = EFAULT;
		break;
	case WSAEINVAL:
		errno = EINVAL;
		break;
	case WSAEMFILE:
		errno = EMFILE;
		break;
	case WSAENOBUFS:
		errno = ENOBUFS;
		break;
	case WSAEMSGSIZE:
		errno = EMSGSIZE;
		break;
	case WSAEAFNOSUPPORT:
	case WSAEPFNOSUPPORT:
		errno = EAFNOSUPPORT;
		break;
	case WSAEPROTONOSUPPORT:
	case WSAESOCKTNOSUPPORT:
		errno = EPROTONOSUPPORT;
		break;
	case WSAEOPNOTSUPP:
		errno = EOPNOTSUPP;
		break;
	case WSAEADDRINUSE:
		errno = EADDRINUSE;
		break;
	case WSAEADDRNOTAVAIL:
		errno = EADDRNOTAVAIL;
		break;
	case WSAECONNREFUSED:
		errno = ECONNREFUSED;
		break;
	case WSAECONNRESET:
		errno = ECONNRESET;
		break;
	case WSAECONNABORTED:
		errno = ECONNABORTED;
		break;
	case WSAESHUTDOWN:
		errno = EPIPE;
		break;
	case WSAENOTCONN:
		errno = ENOTCONN;
		break;
	case WSAEISCONN:
		errno = EISCONN;
		break;
	case WSAETIMEDOUT:
		errno = ETIMEDOUT;
		break;
	case WSAENAMETOOLONG:
		errno = ENAMETOOLONG;
		break;
	case WSAENETDOWN:
	case WSAENETUNREACH:
	case WSAEHOSTUNREACH:
		errno = ENETUNREACH;
		break;
	default:
		/* AF_UNIX reports some failures as Win32 errors. */
		errno = win32_errno_from_win(error);
		break;
	}
}

void
win32_ignore_parameter(const wchar_t *expression, const wchar_t *function,
    const wchar_t *file, unsigned int line, uintptr_t reserved)
{
}
