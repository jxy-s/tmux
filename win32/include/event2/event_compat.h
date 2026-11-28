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

#ifndef WIN32_EVENT2_EVENT_COMPAT_H
#define WIN32_EVENT2_EVENT_COMPAT_H

/*
 * libevent's header, then event_set redirected to win32-event.c, which
 * bridges CRT fds and turns signal events into socketpair reads.
 */

#include_next <event2/event_compat.h>

void	 win32_event_set(struct event *, int, short,
	     void (*)(int, short, void *), void *);
#ifndef WIN32_EVENT_INTERNAL
#define event_set(ev, fd, events, cb, arg)				\
	win32_event_set(ev, fd, events, (void (*)(int, short, void *))(cb), arg)
#endif

#endif
