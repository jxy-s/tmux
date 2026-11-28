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
 * Placeholders that fail with ENOSYS (or report nothing) until the
 * subsystem that implements them lands; each group names its owner.
 */

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include <glob.h>
#include <curses.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <regex.h>
#include <term.h>
#include <termios.h>
#include <unistd.h>

#include "tmux.h"

static int
stub_enosys(void)
{
	errno = ENOSYS;
	return (-1);
}

/* Regex (TRE). */

int
regcomp(regex_t *preg, const char *pattern, int cflags)
{
	return (REG_BADPAT);
}

int
regexec(const regex_t *preg, const char *string, size_t nmatch,
    regmatch_t *pmatch, int eflags)
{
	return (REG_NOMATCH);
}

void
regfree(regex_t *preg)
{
}

/* Terminfo. */

TERMINAL	*cur_term;

int
setupterm(const char *term, int fd, int *errret)
{
	if (errret != NULL)
		*errret = 0;
	return (ERR);
}

int
del_curterm(TERMINAL *t)
{
	return (OK);
}

char *
tigetstr(const char *name)
{
	return ((char *)-1);
}

int
tigetnum(const char *name)
{
	return (-2);
}

int
tigetflag(const char *name)
{
	return (-1);
}

char *
tiparm_s(int expected, int mask, const char *str, ...)
{
	return (NULL);
}

/* IPC. */

int
socketpair(int domain, int type, int protocol, int fds[2])
{
	return (stub_enosys());
}

ssize_t
sendmsg(int fd, const struct msghdr *msg, int flags)
{
	return (stub_enosys());
}

ssize_t
recvmsg(int fd, struct msghdr *msg, int flags)
{
	return (stub_enosys());
}

int
getpeereid(int fd, uid_t *uid, gid_t *gid)
{
	return (stub_enosys());
}

int
fcntl(int fd, int cmd, ...)
{
	return (stub_enosys());
}

int
ioctl(int fd, unsigned long request, ...)
{
	return (stub_enosys());
}

int
poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
	return (stub_enosys());
}

uid_t
getuid(void)
{
	return (0);
}

struct passwd *
getpwuid(uid_t uid)
{
	return (NULL);
}

struct passwd *
getpwnam(const char *name)
{
	return (NULL);
}

struct group *
getgrgid(gid_t gid)
{
	return (NULL);
}

struct group *
getgrnam(const char *name)
{
	return (NULL);
}

/* Processes and signals. */

int
flock(int fd, int operation)
{
	return (0);
}

pid_t
fork(void)
{
	return (stub_enosys());
}

pid_t
waitpid(pid_t pid, int *status, int options)
{
	errno = ECHILD;
	return (-1);
}

int
kill(pid_t pid, int sig)
{
	return (stub_enosys());
}

int
killpg(pid_t pgrp, int sig)
{
	return (stub_enosys());
}

int
setpgid(pid_t pid, pid_t pgid)
{
	return (stub_enosys());
}

pid_t
getppid(void)
{
	return (1);
}

int
sigaction(int sig, const struct sigaction *act, struct sigaction *oact)
{
	if (oact != NULL)
		memset(oact, 0, sizeof *oact);
	return (0);
}

int
sigprocmask(int how, const sigset_t *set, sigset_t *oset)
{
	if (oset != NULL)
		*oset = 0;
	return (0);
}

int
daemon(int nochdir, int noclose)
{
	return (stub_enosys());
}

void
closefrom(int lowfd)
{
}

int
getptmfd(void)
{
	return (INT_MAX);
}

pid_t
fdforkpty(int ptmfd, int *master, char *name, struct termios *tio,
    struct winsize *ws)
{
	return (stub_enosys());
}

/* Terminal (attach). */

char *
ttyname(int fd)
{
	return (NULL);
}

int
tcgetattr(int fd, struct termios *tio)
{
	return (stub_enosys());
}

int
tcsetattr(int fd, int action, const struct termios *tio)
{
	return (stub_enosys());
}

int
tcflush(int fd, int queue)
{
	return (0);
}

void
cfmakeraw(struct termios *tio)
{
	tio->c_iflag &= ~(IMAXBEL|IGNBRK|BRKINT|PARMRK|ISTRIP|INLCR|IGNCR|
	    ICRNL|IXON);
	tio->c_oflag &= ~OPOST;
	tio->c_lflag &= ~(ECHO|ECHONL|ICANON|ISIG|IEXTEN);
	tio->c_cflag &= ~(CSIZE|PARENB);
	tio->c_cflag |= CS8;
}

speed_t
cfgetispeed(const struct termios *tio)
{
	return (tio->c_ispeed);
}

speed_t
cfgetospeed(const struct termios *tio)
{
	return (tio->c_ospeed);
}

int
cfsetispeed(struct termios *tio, speed_t speed)
{
	tio->c_ispeed = speed;
	return (0);
}

int
cfsetospeed(struct termios *tio, speed_t speed)
{
	tio->c_ospeed = speed;
	return (0);
}

/* Paths and files. */

int
glob(const char *pattern, int flags, int (*errfunc)(const char *, int),
    glob_t *g)
{
	memset(g, 0, sizeof *g);
	return (GLOB_NOMATCH);
}

void
globfree(glob_t *g)
{
}
