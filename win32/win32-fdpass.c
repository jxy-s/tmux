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
 * Descriptor passing over AF_UNIX, which on Windows has no SCM_RIGHTS.
 * imsg (compat/imsg-buffer.c) passes at most one descriptor per sendmsg,
 * attached to a message whose header has IMSG_FD_MARK set, and expects to
 * get it back from the recvmsg call whose data completes that header.
 *
 * sendmsg sends the descriptor in-band first, as a private message (a
 * header no imsg user produces, then a record): a socket is duplicated into
 * the peer with WSADuplicateSocket; a console or other CRT fd is replaced
 * by a socket bridged to it in this process (win32-tty.c) and that is
 * duplicated instead. recvmsg follows the imsg message boundaries in the
 * stream, removes private messages, turns their records back into sockets
 * and returns each with the data that completes its message's header.
 *
 * recvmsg peeks and then consumes only what it returns: bytes held back
 * (a second descriptor's message) stay in the socket, which so stays
 * readable for libevent.
 */

#include <sys/types.h>
#include <sys/socket.h>

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"
#include "win32.h"

#define FDPASS_TYPE	0xfffffffeU
#define FDPASS_PEERID	0x57494e33U	/* "WIN3" */
#define FDPASS_FD_MARK	0x80000000U	/* IMSG_FD_MARK */
#define FDPASS_HDRSIZE	16		/* struct imsg_hdr */
#define FDPASS_BUFSIZE	65536

struct fdpass_hdr {
	uint32_t	type;
	uint32_t	len;
	uint32_t	peerid;
	uint32_t	pid;
};

struct fdpass_conn {
	int			 fd;
	DWORD			 peer;		/* if known better than AF_UNIX */

	/* Sending. */
	int			 sent_fd;	/* fd whose record is sent */
	SOCKET			*keep;		/* duplicated, held open */
	u_int			 nkeep;

	/* Receiving. */
	char			*raw;		/* peeked */
	size_t			 rawoff;	/* consumed */
	size_t			 rawlen;
	u_char			 hdr[FDPASS_HDRSIZE];
	size_t			 hdrlen;
	size_t			 remaining;	/* of the current message */
	int			 private;	/* current message is ours */
	struct win32_fdpass	 record;
	size_t			 recordlen;
	int			*fds;		/* received, not yet returned */
	u_int			 nfds;

	struct fdpass_conn	*next;
};

static struct fdpass_conn	*fdpass_conns;
static SRWLOCK			 fdpass_lock = SRWLOCK_INIT;

static struct fdpass_conn *
fdpass_conn(int fd, int create)
{
	struct fdpass_conn	*fc;

	AcquireSRWLockExclusive(&fdpass_lock);
	for (fc = fdpass_conns; fc != NULL; fc = fc->next) {
		if (fc->fd == fd)
			break;
	}
	if (fc == NULL && create) {
		fc = xcalloc(1, sizeof *fc);
		fc->fd = fd;
		fc->sent_fd = -1;
		fc->raw = xmalloc(FDPASS_BUFSIZE);
		fc->next = fdpass_conns;
		fdpass_conns = fc;
	}
	ReleaseSRWLockExclusive(&fdpass_lock);
	return (fc);
}

/* The socket is being closed: drop its state and what it holds open. */
void
win32_fdpass_close(int fd)
{
	struct fdpass_conn	*fc, **fcp;
	u_int			 i;

	AcquireSRWLockExclusive(&fdpass_lock);
	for (fcp = &fdpass_conns; (fc = *fcp) != NULL; fcp = &fc->next) {
		if (fc->fd == fd)
			break;
	}
	if (fc != NULL)
		*fcp = fc->next;
	ReleaseSRWLockExclusive(&fdpass_lock);
	if (fc == NULL)
		return;

	for (i = 0; i < fc->nkeep; i++)
		closesocket(fc->keep[i]);
	for (i = 0; i < fc->nfds; i++)
		close(fc->fds[i]);
	free(fc->keep);
	free(fc->fds);
	free(fc->raw);
	free(fc);
}

/* Send all of a buffer on a socket that may be nonblocking. */
static int
fdpass_send_all(int fd, const char *buf, size_t len)
{
	fd_set	set;
	int	n;

	while (len > 0) {
		n = send((SOCKET)fd, buf, (int)len, 0);
		if (n == SOCKET_ERROR) {
			if (WSAGetLastError() != WSAEWOULDBLOCK) {
				win32_set_errno_wsa();
				return (-1);
			}
			FD_ZERO(&set);
			FD_SET((SOCKET)fd, &set);
			select(0, NULL, &set, NULL, NULL);
			continue;
		}
		buf += n;
		len -= n;
	}
	return (0);
}

/*
 * The peer of a socketpair end is the process that made the pair, even
 * once the other end has been handed to a child; whoever hands it over
 * says where it went.
 */
void
win32_fdpass_peer(int fd, DWORD pid)
{
	fdpass_conn(fd, 1)->peer = pid;
}

static int
fdpass_peer_pid(struct fdpass_conn *fc, DWORD *pid)
{
	ULONG	value;
	DWORD	len;

	if (fc->peer != 0) {
		*pid = fc->peer;
		return (0);
	}
	if (WSAIoctl((SOCKET)fc->fd, SIO_AF_UNIX_GETPEERPID, NULL, 0, &value,
	    sizeof value, &len, NULL, NULL) != 0) {
		win32_set_errno_wsa();
		return (-1);
	}
	*pid = value;
	return (0);
}

/* Send the private message carrying fd ahead of the data. */
static int
fdpass_send_record(struct fdpass_conn *fc, int fd)
{
	struct {
		struct fdpass_hdr	hdr;
		struct win32_fdpass	record;
	}			 msg;
	DWORD			 pid;
	SOCKET			 s;

	if (fdpass_peer_pid(fc, &pid) != 0)
		return (-1);
	memset(&msg, 0, sizeof msg);
	if (win32_fd_is_socket(fd))
		s = (SOCKET)fd;
	else if ((s = win32_tty_export(fd, &msg.record, pid)) ==
	    INVALID_SOCKET)
		return (-1);
	if (WSADuplicateSocketW(s, pid, &msg.record.info) != 0) {
		win32_set_errno_wsa();
		return (-1);
	}

	/*
	 * imsg closes fd once sendmsg returns; the peer may not have made its
	 * descriptor yet, so a duplicate stays open with this connection.
	 */
	fc->keep = xreallocarray(fc->keep, fc->nkeep + 1, sizeof *fc->keep);
	if (!DuplicateHandle(GetCurrentProcess(), (HANDLE)s,
	    GetCurrentProcess(), (HANDLE *)&fc->keep[fc->nkeep], 0, FALSE,
	    DUPLICATE_SAME_ACCESS))
		fc->keep[fc->nkeep] = INVALID_SOCKET;
	else
		fc->nkeep++;

	msg.hdr.type = FDPASS_TYPE;
	msg.hdr.len = sizeof msg;
	msg.hdr.peerid = FDPASS_PEERID;
	return (fdpass_send_all(fc->fd, (char *)&msg, sizeof msg));
}

ssize_t
sendmsg(int fd, const struct msghdr *msg, int flags)
{
	struct fdpass_conn	*fc;
	struct cmsghdr		*cmsg;
	WSABUF			 bufs[IOV_MAX];
	DWORD			 sent;
	int			 i, passfd = -1;

	if (msg->msg_iovlen < 0 || msg->msg_iovlen > IOV_MAX) {
		errno = EINVAL;
		return (-1);
	}
	if (msg->msg_controllen != 0 &&
	    (cmsg = CMSG_FIRSTHDR(msg)) != NULL &&
	    cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS)
		memcpy(&passfd, CMSG_DATA(cmsg), sizeof passfd);

	fc = fdpass_conn(fd, 1);
	if (passfd != -1 && fc->sent_fd != passfd) {
		if (fdpass_send_record(fc, passfd) != 0)
			return (-1);
		fc->sent_fd = passfd;
	}

	for (i = 0; i < msg->msg_iovlen; i++) {
		bufs[i].buf = msg->msg_iov[i].iov_base;
		bufs[i].len = (ULONG)msg->msg_iov[i].iov_len;
	}
	if (WSASend((SOCKET)fd, bufs, msg->msg_iovlen, &sent, 0, NULL,
	    NULL) != 0) {
		/* On EAGAIN the record is not sent again for the same fd. */
		win32_set_errno_wsa();
		return (-1);
	}
	if (sent != 0)
		fc->sent_fd = -1;
	return (sent);
}

/* A record is complete: make its socket and queue it. */
static void
fdpass_import(struct fdpass_conn *fc)
{
	struct win32_fdpass	*rec = &fc->record;
	SOCKET			 s;
	int			 newfd;
	DWORD			 pid;

	s = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO,
	    FROM_PROTOCOL_INFO, &rec->info, 0, WSA_FLAG_NO_HANDLE_INHERIT);
	if (s == INVALID_SOCKET) {
		log_debug("%s: WSASocket failed: %d", __func__,
		    WSAGetLastError());
		newfd = -1;
	} else if ((newfd = win32_fd_socket(s)) != -1) {
		if (rec->kind == WIN32_FDPASS_TTY) {
			if (fdpass_peer_pid(fc, &pid) != 0)
				pid = 0;
			win32_tty_import(newfd, rec, pid);
		}
		else if (rec->kind == WIN32_FDPASS_LAZY)
			win32_bridge_lazy(newfd);
	}
	fc->fds = xreallocarray(fc->fds, fc->nfds + 1, sizeof *fc->fds);
	fc->fds[fc->nfds++] = newfd;
}

/*
 * Move bytes from the raw buffer to the caller's, following message
 * boundaries. Stops before a second header that wants a descriptor, so each
 * call returns at most one; *fdp is set if this call's data completes the
 * header of a message that wants one.
 */
static size_t
fdpass_process(struct fdpass_conn *fc, char *out, size_t outlen, int *fdp)
{
	struct fdpass_hdr	 hdr;
	size_t			 done = 0, n, len;
	u_int			 i;

	while (fc->rawoff < fc->rawlen) {
		if (fc->remaining == 0 && !fc->private) {
			/* Collect a header. */
			n = FDPASS_HDRSIZE - fc->hdrlen;
			if (n > fc->rawlen - fc->rawoff)
				n = fc->rawlen - fc->rawoff;
			memcpy(fc->hdr + fc->hdrlen, fc->raw + fc->rawoff, n);
			fc->hdrlen += n;
			fc->rawoff += n;
			if (fc->hdrlen < FDPASS_HDRSIZE)
				break;
			memcpy(&hdr, fc->hdr, sizeof hdr);
			if (hdr.type == FDPASS_TYPE &&
			    hdr.peerid == FDPASS_PEERID) {
				fc->private = 1;
				fc->recordlen = 0;
				fc->remaining = hdr.len - FDPASS_HDRSIZE;
				fc->hdrlen = 0;
				continue;
			}
			if ((hdr.len & FDPASS_FD_MARK) && *fdp != -1) {
				/* One descriptor per call: leave it. */
				fc->rawoff -= n;
				fc->hdrlen -= n;
				break;
			}
			if (outlen - done < FDPASS_HDRSIZE) {
				fc->rawoff -= n;
				fc->hdrlen -= n;
				break;
			}
			memcpy(out + done, fc->hdr, FDPASS_HDRSIZE);
			done += FDPASS_HDRSIZE;
			fc->hdrlen = 0;
			len = hdr.len & ~FDPASS_FD_MARK;
			fc->remaining = len > FDPASS_HDRSIZE ?
			    len - FDPASS_HDRSIZE : 0;
			if (hdr.len & FDPASS_FD_MARK) {
				if (fc->nfds != 0) {
					*fdp = fc->fds[0];
					for (i = 1; i < fc->nfds; i++)
						fc->fds[i - 1] = fc->fds[i];
					fc->nfds--;
				} else
					log_debug("%s: no descriptor", __func__);
			}
			continue;
		}

		n = fc->rawlen - fc->rawoff;
		if (n > fc->remaining)
			n = fc->remaining;
		if (fc->private) {
			len = sizeof fc->record - fc->recordlen;
			if (len > n)
				len = n;
			memcpy((char *)&fc->record + fc->recordlen,
			    fc->raw + fc->rawoff, len);
			fc->recordlen += len;
			fc->rawoff += n;
			fc->remaining -= n;
			if (fc->remaining == 0) {
				fc->private = 0;
				if (fc->recordlen == sizeof fc->record)
					fdpass_import(fc);
			}
			continue;
		}
		if (n > outlen - done)
			n = outlen - done;
		if (n == 0)
			break;
		memcpy(out + done, fc->raw + fc->rawoff, n);
		done += n;
		fc->rawoff += n;
		fc->remaining -= n;
	}
	return (done);
}

/* Remove the bytes processed from the socket. */
static int
fdpass_consume(struct fdpass_conn *fc)
{
	char	buf[4096];
	size_t	left = fc->rawoff;
	int	n;

	while (left > 0) {
		n = recv((SOCKET)fc->fd, buf,
		    (int)(left < sizeof buf ? left : sizeof buf), 0);
		if (n <= 0) {
			win32_set_errno_wsa();
			return (-1);
		}
		left -= n;
	}
	return (0);
}

ssize_t
recvmsg(int fd, struct msghdr *msg, int flags)
{
	struct fdpass_conn	*fc;
	struct cmsghdr		*cmsg;
	char			*out;
	size_t			 outlen, done;
	int			 n, passfd = -1;

	if (msg->msg_iovlen != 1) {
		errno = EINVAL;
		return (-1);
	}
	out = msg->msg_iov[0].iov_base;
	outlen = msg->msg_iov[0].iov_len;
	fc = fdpass_conn(fd, 1);

	for (;;) {
		n = recv((SOCKET)fd, fc->raw, FDPASS_BUFSIZE, MSG_PEEK);
		if (n == SOCKET_ERROR) {
			win32_set_errno_wsa();
			return (-1);
		}
		if (n == 0) {
			done = 0;
			break;
		}
		fc->rawlen = n;
		fc->rawoff = 0;
		done = fdpass_process(fc, out, outlen, &passfd);
		if (fdpass_consume(fc) != 0)
			return (-1);
		/* Only a private message (or part of one): look again. */
		if (done != 0 || fc->rawoff == 0)
			break;
	}

	msg->msg_flags = 0;
	if (passfd != -1 && msg->msg_controllen >= CMSG_SPACE(sizeof passfd)) {
		cmsg = CMSG_FIRSTHDR(msg);
		cmsg->cmsg_len = CMSG_LEN(sizeof passfd);
		cmsg->cmsg_level = SOL_SOCKET;
		cmsg->cmsg_type = SCM_RIGHTS;
		memcpy(CMSG_DATA(cmsg), &passfd, sizeof passfd);
		msg->msg_controllen = CMSG_SPACE(sizeof passfd);
	} else {
		if (passfd != -1)
			close(passfd);
		msg->msg_controllen = 0;
	}
	return (done);
}
