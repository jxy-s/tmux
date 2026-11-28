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

#ifndef WIN32_SYS_SOCKET_H
#define WIN32_SYS_SOCKET_H

#include <sys/uio.h>

/* Winsock supplies the socket API; this adds what POSIX has beyond it. */

#define SHUT_RD		SD_RECEIVE
#define SHUT_WR		SD_SEND
#define SHUT_RDWR	SD_BOTH

struct msghdr {
	void		*msg_name;
	socklen_t	 msg_namelen;
	struct iovec	*msg_iov;
	int		 msg_iovlen;
	void		*msg_control;
	socklen_t	 msg_controllen;
	int		 msg_flags;
};

/*
 * struct cmsghdr is Winsock's WSACMSGHDR (ws2def.h renames it); its CMSG_*
 * macros read WSAMSG fields, so replace them with ones for struct msghdr.
 */
#undef CMSG_ALIGN
#undef CMSG_DATA
#undef CMSG_FIRSTHDR
#undef CMSG_LEN
#undef CMSG_NXTHDR
#undef CMSG_SPACE
#define SCM_RIGHTS	1
#define CMSG_ALIGN(len)	(((len) + sizeof(size_t) - 1) & ~(sizeof(size_t) - 1))
#define CMSG_SPACE(len)	(CMSG_ALIGN(sizeof(struct cmsghdr)) + CMSG_ALIGN(len))
#define CMSG_LEN(len)	(CMSG_ALIGN(sizeof(struct cmsghdr)) + (len))
#define CMSG_DATA(cmsg)								((unsigned char *)(cmsg) + CMSG_ALIGN(sizeof(struct cmsghdr)))
#define CMSG_FIRSTHDR(mhdr)							((mhdr)->msg_controllen >= sizeof(struct cmsghdr) ?			    (struct cmsghdr *)(mhdr)->msg_control : NULL)
#define CMSG_NXTHDR(mhdr, cmsg)	NULL

/* The Winsock calls, with errno and fd registration. */
int	 win32_socket(int, int, int);
int	 win32_accept(int, struct sockaddr *, socklen_t *);
int	 win32_connect(int, const struct sockaddr *, socklen_t);
int	 win32_bind(int, const struct sockaddr *, socklen_t);
int	 win32_listen(int, int);
int	 win32_shutdown(int, int);
#ifndef WIN32_SOCKET_INTERNAL
#define socket(d, t, p)		win32_socket(d, t, p)
#define accept(fd, sa, len)	win32_accept(fd, sa, len)
#define connect(fd, sa, len)	win32_connect(fd, sa, len)
#define bind(fd, sa, len)	win32_bind(fd, sa, len)
#define listen(fd, n)		win32_listen(fd, n)
#define shutdown(fd, how)	win32_shutdown(fd, how)
#endif

ssize_t	 sendmsg(int, const struct msghdr *, int);
ssize_t	 recvmsg(int, struct msghdr *, int);
int	 socketpair(int, int, int, int[2]);

#endif
