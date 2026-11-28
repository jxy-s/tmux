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
 * Signals. Windows has no asynchronous signals between processes, so they
 * are synthesized: the console control handler (SIGINT, SIGHUP, SIGTERM),
 * child exits (SIGCHLD), client resizes (SIGWINCH) and kill() of this
 * process all call win32_signal_deliver. A signal event (signal_set, i.e.
 * event_set with EV_SIGNAL) becomes a read event on its own socketpair, and
 * delivery writes the signal number into it, the self-pipe libevent's own
 * signal code would use.
 */

#define WIN32_EVENT_INTERNAL

#include <sys/types.h>
#include <sys/socket.h>

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"
#include "win32.h"

struct signal_event {
	struct event		*ev;
	int			 signo;
	void			(*cb)(int, short, void *);
	void			*arg;
	int			 fds[2];
	struct signal_event	*next;
};

static struct signal_event	*signal_events;
static void			(*signal_handlers[NSIG])(int);
static sigset_t			 signal_mask;
static SRWLOCK			 signal_lock = SRWLOCK_INIT;

static void
signal_event_cb(int fd, short events, void *arg)
{
	struct signal_event	*se = arg;
	u_char			 buf[64];
	int			 n, i, fire = 0;

	while ((n = read(fd, buf, sizeof buf)) > 0) {
		for (i = 0; i < n; i++) {
			if (buf[i] == se->signo)
				fire = 1;
		}
	}
	if (fire)
		se->cb(se->signo, EV_SIGNAL, se->arg);
}

/*
 * event_set for an EV_SIGNAL event: point it at the read end of a
 * socketpair owned by this event.
 */
void
win32_signal_event_set(struct event *ev, int signo, short events,
    void (*cb)(int, short, void *), void *arg)
{
	struct signal_event	*se;

	AcquireSRWLockExclusive(&signal_lock);
	for (se = signal_events; se != NULL; se = se->next) {
		if (se->ev == ev)
			break;
	}
	if (se == NULL) {
		se = xcalloc(1, sizeof *se);
		se->ev = ev;
		if (win32_socketpair(AF_UNIX, SOCK_STREAM, 0, se->fds) != 0)
			fatal("socketpair failed");
		setblocking(se->fds[0], 0);
		setblocking(se->fds[1], 0);
		se->next = signal_events;
		signal_events = se;
	}
	se->signo = signo;
	se->cb = cb;
	se->arg = arg;
	ReleaseSRWLockExclusive(&signal_lock);

	event_set(ev, se->fds[0], EV_READ|(events & EV_PERSIST),
	    signal_event_cb, se);
}

/* Default action for a signal nobody handles. */
static void
signal_default(int signo)
{
	switch (signo) {
	case SIGCHLD:
	case SIGCONT:
	case SIGWINCH:
		return;
	}
	_exit(128 + signo);
}

/* Deliver a signal to this process. Safe from any thread. */
void
win32_signal_deliver(int signo)
{
	struct signal_event	*se;
	u_char			 byte = signo;
	int			 delivered = 0;
	void			(*handler)(int);

	if (signo <= 0 || signo >= NSIG)
		return;
	AcquireSRWLockShared(&signal_lock);
	for (se = signal_events; se != NULL; se = se->next) {
		if (se->signo == signo) {
			send((SOCKET)se->fds[1], (char *)&byte, 1, 0);
			delivered = 1;
		}
	}
	handler = signal_handlers[signo];
	ReleaseSRWLockShared(&signal_lock);

	if (delivered || handler == SIG_IGN)
		return;
	if (handler != NULL && handler != SIG_DFL) {
		handler(signo);
		return;
	}
	signal_default(signo);
}

static BOOL WINAPI
signal_console_handler(DWORD type)
{
	switch (type) {
	case CTRL_C_EVENT:
	case CTRL_BREAK_EVENT:
		win32_signal_deliver(SIGINT);
		return (TRUE);
	case CTRL_CLOSE_EVENT:
		win32_signal_deliver(SIGHUP);
		/* The process ends when this returns; let the loop run. */
		Sleep(2000);
		return (TRUE);
	case CTRL_LOGOFF_EVENT:
	case CTRL_SHUTDOWN_EVENT:
		win32_signal_deliver(SIGTERM);
		Sleep(2000);
		return (TRUE);
	}
	return (FALSE);
}

static void
signal_init(void)
{
	SetConsoleCtrlHandler(signal_console_handler, TRUE);
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) __attribute__((used))
static void (*signal_init_p)(void) = signal_init;

int
sigaction(int signo, const struct sigaction *act, struct sigaction *oact)
{
	if (signo <= 0 || signo >= NSIG) {
		errno = EINVAL;
		return (-1);
	}
	AcquireSRWLockExclusive(&signal_lock);
	if (oact != NULL) {
		memset(oact, 0, sizeof *oact);
		oact->sa_handler = signal_handlers[signo];
	}
	if (act != NULL)
		signal_handlers[signo] = act->sa_handler;
	ReleaseSRWLockExclusive(&signal_lock);
	return (0);
}

/*
 * Delivery goes through the event loop, so blocking has nothing to defer;
 * the mask is only remembered.
 */
int
sigprocmask(int how, const sigset_t *set, sigset_t *oset)
{
	if (oset != NULL)
		*oset = signal_mask;
	if (set == NULL)
		return (0);
	switch (how) {
	case SIG_BLOCK:
		signal_mask |= *set;
		break;
	case SIG_UNBLOCK:
		signal_mask &= ~*set;
		break;
	case SIG_SETMASK:
		signal_mask = *set;
		break;
	default:
		errno = EINVAL;
		return (-1);
	}
	return (0);
}
