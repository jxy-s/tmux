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
 * callback. Closing the CRT fd lets a writer drain first; so does exit.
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
#define BRIDGE_DRAIN_MS	5000

struct bridge {
	int		 fd;		/* the CRT fd */
	int		 user;		/* socket given to libevent */
	int		 thread_end;	/* socket the threads use */
	int		 flags;
	HANDLE		 reader;
	HANDLE		 writer;
	struct bridge	*next;
};

static struct bridge	*bridges;
static SRWLOCK		 bridge_lock = SRWLOCK_INIT;
static int		 bridge_atexit_done;

static DWORD WINAPI
bridge_reader(void *arg)
{
	struct bridge	*b = arg;
	char		 buf[16384];
	int		 n, off, sent;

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
	int		 n, off, written;

	for (;;) {
		n = recv((SOCKET)b->thread_end, buf, sizeof buf, 0);
		if (n <= 0)
			break;
		for (off = 0; off < n; off += written) {
			written = _write(b->fd, buf + off, n - off);
			if (written <= 0)
				return (0);
		}
	}
	return (0);
}

static void
bridge_drain(struct bridge *b)
{
	if (b->writer == NULL)
		return;
	shutdown((SOCKET)b->user, SD_SEND);
	WaitForSingleObject(b->writer, BRIDGE_DRAIN_MS);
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
 * A socket bridged both ways to a duplicate of a CRT fd, for passing the
 * fd to another process (win32-fdpass.c). The duplicate is never closed
 * by tmux, so the bridge lasts until exit.
 */
int
win32_bridge_fd(int fd)
{
	int	dup;

	if ((dup = _dup(fd)) == -1)
		return (-1);
	return (bridge_get(dup, BRIDGE_READ|BRIDGE_WRITE));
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

struct bufferevent *
win32_bufferevent_new(int fd, bufferevent_data_cb readcb,
    bufferevent_data_cb writecb, bufferevent_event_cb errorcb, void *arg)
{
	int	flags = 0;

	if (fd >= 0 && !win32_fd_is_socket(fd)) {
		if (readcb != NULL)
			flags |= BRIDGE_READ;
		if (writecb != NULL)
			flags |= BRIDGE_WRITE;
		if ((fd = bridge_get(fd, flags)) == -1)
			return (NULL);
	}
	return (bufferevent_new(fd, readcb, writecb, errorcb, arg));
}
