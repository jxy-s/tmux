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
 * libevent's Windows backend watches only sockets. event_set and
 * bufferevent_new are wrapped (see win32/include/event2) so that a CRT fd
 * (a file, pipe or console) is replaced by one end of a socketpair, with a
 * thread copying between the fd and the other end: a reader thread for
 * EV_READ or a read callback, a writer thread for EV_WRITE or a write
 * callback. Closing the CRT fd lets a writer drain first; so does exit. A
 * writer whose _write fails ends its socket, and a write-only bufferevent
 * reports that as a write error with the writer's errno.
 * EV_SIGNAL events go to win32-signal.c.
 */

#define WIN32_EVENT_INTERNAL

#include <sys/types.h>
#include <sys/socket.h>

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"
#include "win32.h"

#define BRIDGE_READ	0x1
#define BRIDGE_WRITE	0x2
#define BRIDGE_LAZY	0x4	/* read only once the far end asks */
#define BRIDGE_PASSED	0x8	/* user socket given to another process */
#define BRIDGE_DRAIN_MS	5000

struct bridge {
	int		 fd;		/* the CRT fd */
	int		 user;		/* socket given to libevent */
	int		 thread_end;	/* socket the threads use */
	int		 flags;
	HANDLE		 reader;
	HANDLE		 writer;
	volatile LONG	 writing;	/* writer between recv and _write */
	volatile LONG	 error;		/* errno of the writer's failed _write */
	bufferevent_data_cb writecb;	/* a write-only bufferevent's */
	bufferevent_event_cb errorcb;
	void		*cbarg;
	struct bridge	*next;
};

static struct bridge	*bridges;
static SRWLOCK		 bridge_lock = SRWLOCK_INIT;
static int		 bridge_atexit_done;
static int		 bridge_stdin = -1;	/* passed stdin's socket */

static DWORD WINAPI
bridge_reader(void *arg)
{
	struct bridge	*b = arg;
	char		 buf[16384];
	int		 n, off, sent;

	/* A lazy bridge waits for the byte the reading side sends. */
	if ((b->flags & BRIDGE_LAZY) &&
	    recv((SOCKET)b->thread_end, buf, 1, 0) != 1)
		return (0);
	for (;;) {
		n = _read(b->fd, buf, sizeof buf);
		if (n <= 0)
			break;
		for (off = 0; off < n; off += sent) {
			sent = send((SOCKET)b->thread_end, buf + off, n - off,
			    0);
			if (sent <= 0)
				return (0);
		}
	}
	shutdown((SOCKET)b->thread_end, SD_SEND);
	return (0);
}

static DWORD WINAPI
bridge_writer(void *arg)
{
	struct bridge	*b = arg;
	char		 buf[16384];
	int		 n, off, written, error;

	for (;;) {
		n = recv((SOCKET)b->thread_end, buf, sizeof buf, 0);
		if (n <= 0)
			break;
		InterlockedExchange(&b->writing, 1);
		for (off = 0; off < n; off += written) {
			written = _write(b->fd, buf + off, n - off);
			if (written <= 0) {
				/* The CRT's errno for a broken pipe is not EPIPE. */
				error = EIO;
				if (written < 0)
					error = win32_errno_from_win(
					    GetLastError());
				InterlockedExchange(&b->error, error);
				InterlockedExchange(&b->writing, 0);
				/* The user socket sees end of file. */
				shutdown((SOCKET)b->thread_end, SD_BOTH);
				return (0);
			}
		}
		InterlockedExchange(&b->writing, 0);
	}
	return (0);
}

/*
 * At exit, let the writer finish what was sent. Its recv can miss the end of
 * file from shutdown (a Windows AF_UNIX race), so once nothing is left unread
 * wake it from its own end. A passed socket has another process holding a
 * copy, so end of file may never come before that process lets go: wait only
 * until nothing is left unread or being written.
 */
static void
bridge_drain(struct bridge *b)
{
	u_long	pending;
	DWORD	start;

	if (b->writer == NULL)
		return;
	start = GetTickCount();
	if (~b->flags & BRIDGE_PASSED) {
		shutdown((SOCKET)b->user, SD_SEND);
		while (WaitForSingleObject(b->writer, 10) == WAIT_TIMEOUT &&
		    GetTickCount() - start < BRIDGE_DRAIN_MS) {
			if (ioctlsocket((SOCKET)b->thread_end, FIONREAD,
			    &pending) == 0 && pending == 0)
				shutdown((SOCKET)b->thread_end, SD_BOTH);
		}
		return;
	}
	while (GetTickCount() - start < BRIDGE_DRAIN_MS) {
		if (ioctlsocket((SOCKET)b->thread_end, FIONREAD, &pending) != 0)
			break;
		if (pending == 0 && b->writing == 0)
			break;
		if (WaitForSingleObject(b->writer, 1) == WAIT_OBJECT_0)
			break;
	}
}

static void
bridge_atexit(void)
{
	struct bridge	*b;

	AcquireSRWLockShared(&bridge_lock);
	for (b = bridges; b != NULL; b = b->next)
		bridge_drain(b);
	ReleaseSRWLockShared(&bridge_lock);
}

/* Return the socket to use in place of a CRT fd, starting threads needed. */
static int
bridge_get(int fd, int flags)
{
	struct bridge	*b;
	int		 pair[2];

	AcquireSRWLockExclusive(&bridge_lock);
	for (b = bridges; b != NULL; b = b->next) {
		if (b->fd == fd)
			break;
	}
	if (b == NULL) {
		if (win32_socketpair(pair) != 0) {
			ReleaseSRWLockExclusive(&bridge_lock);
			return (-1);
		}
		b = xcalloc(1, sizeof *b);
		b->fd = fd;
		b->user = pair[0];
		b->thread_end = pair[1];
		setblocking(b->user, 0);
		b->next = bridges;
		bridges = b;
		if (!bridge_atexit_done) {
			atexit(bridge_atexit);
			bridge_atexit_done = 1;
		}
	}
	if ((flags & BRIDGE_READ) && b->reader == NULL)
		b->reader = CreateThread(NULL, 0, bridge_reader, b, 0, NULL);
	if ((flags & BRIDGE_WRITE) && b->writer == NULL)
		b->writer = CreateThread(NULL, 0, bridge_writer, b, 0, NULL);
	b->flags |= flags;
	ReleaseSRWLockExclusive(&bridge_lock);
	return (b->user);
}

/*
 * A socket bridged to a duplicate of a CRT fd, for passing the fd to
 * another process (win32-fdpass.c). The duplicate is never closed by tmux,
 * so the bridge lasts until exit. Passed stdin is read only once the other
 * process starts reading (win32_bridge_arm): on Unix both share the
 * descriptor and the server reads a client's stdin only in control mode,
 * so the client keeps it for source-file - and the like. Anything else is
 * only written to.
 */
int
win32_bridge_fd(int fd, int *lazy)
{
	static BOOL	(WINAPI *compare)(HANDLE, HANDLE);
	HANDLE		 h, in;
	int		 dup, flags = BRIDGE_WRITE;

	/* CompareObjectHandles (Windows 10) has no import library here. */
	if (compare == NULL)
		compare = (void *)GetProcAddress(GetModuleHandleW(
		    L"kernelbase.dll"), "CompareObjectHandles");
	h = (HANDLE)_get_osfhandle(fd);
	in = GetStdHandle(STD_INPUT_HANDLE);
	*lazy = (compare != NULL && h != INVALID_HANDLE_VALUE &&
	    in != NULL && in != INVALID_HANDLE_VALUE && compare(h, in));
	if (*lazy)
		flags = BRIDGE_READ|BRIDGE_LAZY;
	flags |= BRIDGE_PASSED;
	if ((dup = _dup(fd)) == -1)
		return (-1);
	fd = bridge_get(dup, flags);
	if (*lazy)
		bridge_stdin = fd;
	return (fd);
}

/*
 * The socket to poll and read in place of fd. Once stdin has been passed to
 * the server a thread here reads it, so what the server left unread is in
 * that thread's socket, not in stdin.
 */
int
win32_bridge_input(int fd)
{
	static int	armed;
	int		s;

	if (fd < 0 || win32_fd_is_socket(fd))
		return (fd);
	if (fd == STDIN_FILENO) {
		if ((s = win32_tty_input()) != -1)
			return (s);
		if (bridge_stdin != -1) {
			/* The server may never have; a second is not read. */
			if (!armed)
				send((SOCKET)bridge_stdin, "", 1, 0);
			armed = 1;
			return (bridge_stdin);
		}
	}
	return (bridge_get(fd, BRIDGE_READ));
}

/*
 * Sockets whose far end is a lazy bridge, not yet asked to read. Its own
 * lock: close() updates it, and bridge_get closes sockets holding
 * bridge_lock.
 */
static int	*bridge_lazy;
static u_int	 bridge_nlazy;
static SRWLOCK	 bridge_lazy_lock = SRWLOCK_INIT;

void
win32_bridge_lazy(int fd)
{
	AcquireSRWLockExclusive(&bridge_lazy_lock);
	bridge_lazy = xreallocarray(bridge_lazy, bridge_nlazy + 1,
	    sizeof *bridge_lazy);
	bridge_lazy[bridge_nlazy++] = fd;
	ReleaseSRWLockExclusive(&bridge_lazy_lock);
}

/* Forget fd as a lazy bridge's end; returns 1 if it was one. */
int
win32_bridge_unlazy(int fd)
{
	u_int	i;
	int	found = 0;

	AcquireSRWLockExclusive(&bridge_lazy_lock);
	for (i = 0; i < bridge_nlazy; i++) {
		if (bridge_lazy[i] == fd) {
			bridge_lazy[i] = bridge_lazy[--bridge_nlazy];
			found = 1;
			break;
		}
	}
	ReleaseSRWLockExclusive(&bridge_lazy_lock);
	return (found);
}

/* Something is about to read fd: if it is a lazy bridge's, start it. */
static void
bridge_arm(int fd)
{
	if (win32_bridge_unlazy(fd))
		send((SOCKET)fd, "", 1, 0);
}

/*
 * Called by close() for a CRT fd: drain and remove its bridge, if any. The
 * reader thread may be blocked in a read on the fd; cancel it and let it
 * end on its own.
 */
void
win32_bridge_close(int fd)
{
	struct bridge	*b, **bp;

	AcquireSRWLockExclusive(&bridge_lock);
	for (bp = &bridges; (b = *bp) != NULL; bp = &b->next) {
		if (b->fd == fd)
			break;
	}
	if (b != NULL)
		*bp = b->next;
	ReleaseSRWLockExclusive(&bridge_lock);
	if (b == NULL)
		return;

	bridge_drain(b);
	if (b->reader != NULL) {
		CancelSynchronousIo(b->reader);
		CloseHandle(b->reader);
	}
	if (b->writer != NULL)
		CloseHandle(b->writer);
	close(b->user);
	close(b->thread_end);
	/* Thread arguments may still be in use; the struct is not freed. */
}

void
win32_event_set(struct event *ev, int fd, short events,
    void (*cb)(int, short, void *), void *arg)
{
	int	flags = 0;

	if (events & EV_SIGNAL) {
		win32_signal_event_set(ev, fd, events, cb, arg);
		return;
	}
	if ((events & EV_READ) && win32_fd_is_socket(fd))
		bridge_arm(fd);
	if (fd >= 0 && !win32_fd_is_socket(fd)) {
		if (events & EV_READ)
			flags |= BRIDGE_READ;
		if (events & EV_WRITE)
			flags |= BRIDGE_WRITE;
		if ((fd = bridge_get(fd, flags)) == -1)
			fatal("event bridge failed");
	}
	event_set(ev, fd, events, (event_callback_fn)cb, arg);
}

static void
bridge_write_cb(struct bufferevent *bev, void *arg)
{
	struct bridge	*b = arg;

	b->writecb(bev, b->cbarg);
}

/* A writer's failed _write, reported as the write error it was. */
static void
bridge_error_cb(struct bufferevent *bev, short what, void *arg)
{
	struct bridge	*b = arg;

	if (b->error != 0) {
		what = EVBUFFER_WRITE|EVBUFFER_ERROR;
		errno = b->error;
	}
	b->errorcb(bev, what, b->cbarg);
}

struct bufferevent *
win32_bufferevent_new(int fd, bufferevent_data_cb readcb,
    bufferevent_data_cb writecb, bufferevent_event_cb errorcb, void *arg)
{
	struct bufferevent	*bev;
	struct bridge		*b;
	int			 crt_fd = fd, flags = 0;

	if (readcb != NULL && win32_fd_is_socket(fd)) {
		bridge_arm(fd);
		/* Not in event_set: tty.c, which uses that, sets raw mode. */
		win32_tty_read_lines(fd);
	}
	if (fd < 0 || win32_fd_is_socket(fd))
		return (bufferevent_new(fd, readcb, writecb, errorcb, arg));

	if (readcb != NULL)
		flags |= BRIDGE_READ;
	if (writecb != NULL)
		flags |= BRIDGE_WRITE;
	if ((fd = bridge_get(fd, flags)) == -1)
		return (NULL);
	if (readcb != NULL || writecb == NULL || errorcb == NULL)
		return (bufferevent_new(fd, readcb, writecb, errorcb, arg));

	/*
	 * Write only: on Unix the write itself fails, here the writer thread's
	 * does after libevent's succeeded. Watch for its end of file too.
	 */
	AcquireSRWLockShared(&bridge_lock);
	for (b = bridges; b != NULL; b = b->next) {
		if (b->fd == crt_fd)
			break;
	}
	ReleaseSRWLockShared(&bridge_lock);
	if (b == NULL)
		return (bufferevent_new(fd, readcb, writecb, errorcb, arg));
	b->writecb = writecb;
	b->errorcb = errorcb;
	b->cbarg = arg;
	bev = bufferevent_new(fd, NULL, bridge_write_cb, bridge_error_cb, b);
	if (bev != NULL)
		bufferevent_enable(bev, EV_READ);
	return (bev);
}

int
win32_evbuffer_read(struct evbuffer *evb, int fd, int howmuch)
{
	int	n;

	if ((fd = win32_bridge_input(fd)) == -1)
		return (-1);
	if ((n = evbuffer_read(evb, fd, howmuch)) == -1)
		win32_set_errno_wsa();
	return (n);
}
