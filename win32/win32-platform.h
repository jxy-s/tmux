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
 * Forced include (/FI) for every tmux translation unit on Windows. It pulls
 * in the Windows and CRT headers first, so that their include guards make
 * the later upstream #includes no-ops, then supplies the POSIX types and
 * declarations the stub headers in win32/include build on.
 *
 * The CRT's own POSIX-style names (read, close, ...) are hidden with
 * _CRT_DECLARE_NONSTDC_NAMES so that the declarations here can use POSIX
 * signatures; functions whose CRT behaviour is acceptable still resolve to
 * the CRT through oldnames.lib.
 */

#ifndef WIN32_PLATFORM_H
#define WIN32_PLATFORM_H

#define _WIN32_WINNT 0x0A00
#define NTDDI_VERSION 0x0A000006
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define NOGDI
#define NOSERVICE
#define NOMCX
#define NOIME
#define _CRT_DECLARE_NONSTDC_NAMES 0
#define _CRT_SECURE_NO_WARNINGS
#define _CRT_NONSTDC_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS

#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>

#include <direct.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <limits.h>
#include <locale.h>
#include <process.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <wchar.h>

/* Windows macros that collide with tmux identifiers. */
#undef ERROR
#undef DELETE
#undef IN
#undef OUT
#undef OPTIONAL
#undef CONST
#undef small
#undef interface


typedef SSIZE_T		 ssize_t;
typedef int		 pid_t;
typedef unsigned int	 uid_t;
typedef unsigned int	 gid_t;
typedef unsigned short	 mode_t;
typedef long long	 off_t;
typedef unsigned short	 ino_t;
typedef unsigned int	 dev_t;
typedef unsigned int	 nlink_t;
typedef long long	 blkcnt_t;
typedef unsigned int	 id_t;
typedef char		*caddr_t;
typedef int		 socklen_t_unused;

#define STDIN_FILENO	0
#define STDOUT_FILENO	1
#define STDERR_FILENO	2

#ifndef PATH_MAX
#define PATH_MAX	1024
#endif
#define MAXPATHLEN	PATH_MAX

#define strcasecmp	_stricmp
#define strncasecmp	_strnicmp
#define isascii		__isascii
#define fseeko		_fseeki64
#define ftello		_ftelli64

/*
 * The CRT's setvbuf rejects a zero size and treats _IOLBF as full
 * buffering; line-buffered streams become unbuffered so output is never
 * held back.
 */
#define setvbuf(f, buf, mode, size) win32_setvbuf(f, buf, mode, size)
int	 win32_setvbuf(FILE *, char *, int, size_t);

/*
 * strftime as glibc's: unknown conversions are copied through (the CRT's
 * rejects the whole format), and %s, %k, %l and %P are understood.
 */
#define strftime(s, max, fmt, tm) win32_strftime(s, max, fmt, tm)
size_t	 win32_strftime(char *, size_t, const char *, const struct tm *);

/*
 * A stable qsort, as glibc's merge sort is in practice: the CRT's is not,
 * and tmux's sort comparisons can tie (sort.c).
 */
#define qsort(base, n, size, cmp) win32_qsort(base, n, size, cmp)
void	 win32_qsort(void *, size_t, size_t,
	     int (*)(const void *, const void *));

/* fopen with path translation (win32-path.c) and always binary. */
#define fopen(path, mode) win32_fopen(path, mode)
FILE	*win32_fopen(const char *, const char *);

char	*realpath(const char *, char *);
const char *win32_login_shell(void);

/*
 * The system shell: Git for Windows' sh.exe, else %COMSPEC%, found before
 * main. An array, so it can initialize options-table.c's default.
 */
#define _PATH_BSHELL	win32_bshell
extern char	 win32_bshell[];

/* Process creation in place of fork-and-exec (win32-process.c). */
struct environ;
struct win32_spawn {
	const char	 *file;		/* searched in PATH if bare */
	char *const	 *argv;		/* argv[0] is what the child sees */
	struct environ	 *env;		/* NULL: this process's */
	const char	 *cwd;		/* NULL: this process's */
	int		  fds[3];	/* -1: NUL; unused with a console */
	void		 *console;	/* HPCON, or NULL */
	void		**job;		/* out: duplicate of the child's job */
	void		(*exited)(void *); /* called on exit, any thread */
	void		 *exited_arg;
};
pid_t	 win32_spawn(const struct win32_spawn *);
int	 win32_child_running(pid_t);
pid_t	 win32_spawn_job(const char *, int, char **, struct environ *,
	     const char *, const char *, const char *, int, int);
pid_t	 win32_spawn_pipe(const char *, int, int, int);
struct window_pane;
struct winsize;
pid_t	 win32_spawn_pane(struct window_pane *, struct environ *,
	     const char *, const struct winsize *);
pid_t	 win32_spawn_job_pty(const char *, int, char **, struct environ *,
	     const char *, const char *, const char *, const struct winsize *,
	     int *, char *);
int	 win32_path_absolute(const char *);
void	 win32_slashes(char *);
char	*ctime_r(const time_t *, char *);
int	 getpagesize(void);

char	*strdup(const char *);
int	 putenv(const char *);
FILE	*fdopen(int, const char *);
int	 fileno(FILE *);
void	 tzset(void);

int	 setenv(const char *, const char *, int);
int	 unsetenv(const char *);
#define HAVE_SETENV

#define CLOCK_REALTIME	0
#define CLOCK_MONOTONIC	1
int	 clock_gettime(int, struct timespec *);
#define HAVE_CLOCK_GETTIME

struct tm	*localtime_r(const time_t *, struct tm *);
struct tm	*gmtime_r(const time_t *, struct tm *);
time_t		 timegm(struct tm *);

/*
 * The CRT's environ is a function-call macro, which would break struct
 * environ. This is a plain copy of the CRT pointer instead, refreshed by
 * setenv and unsetenv.
 */
#undef environ
extern char **environ;

/*
 * struct stat with POSIX-sized ids (the CRT's has short st_uid, too small
 * for the SID ids). One macro renames both the tag and the function, which
 * fill ownership and permissions from the file's security descriptor.
 */
#define stat		win32_stat
#define fstat		win32_fstat
struct win32_stat {
	dev_t	st_dev;
	ino_t	st_ino;
	mode_t	st_mode;
	nlink_t	st_nlink;
	uid_t	st_uid;
	gid_t	st_gid;
	dev_t	st_rdev;
	off_t	st_size;
	time_t	st_atime;
	time_t	st_mtime;
	time_t	st_ctime;
};
int	 win32_stat(const char *, struct win32_stat *);
int	 win32_fstat(int, struct win32_stat *);

/* Mode bits; the CRT has only the owner read/write/exec ones. */
#define S_IFMT		_S_IFMT
#define S_IFDIR		_S_IFDIR
#define S_IFCHR		_S_IFCHR
#define S_IFIFO		_S_IFIFO
#define S_IFREG		_S_IFREG
#define S_IFLNK		0120000
#define S_IFSOCK	0140000
#define S_ISDIR(m)	(((m) & S_IFMT) == S_IFDIR)
#define S_ISREG(m)	(((m) & S_IFMT) == S_IFREG)
#define S_ISCHR(m)	(((m) & S_IFMT) == S_IFCHR)
#define S_ISFIFO(m)	(((m) & S_IFMT) == _S_IFIFO)
#define S_ISLNK(m)	(((m) & S_IFMT) == S_IFLNK)
#define S_ISSOCK(m)	(((m) & S_IFMT) == S_IFSOCK)
#define S_IRWXU		0700
#define S_IRUSR		0400
#define S_IWUSR		0200
#define S_IXUSR		0100
#define S_IRWXG		0070
#define S_IRGRP		0040
#define S_IWGRP		0020
#define S_IXGRP		0010
#define S_IRWXO		0007
#define S_IROTH		0004
#define S_IWOTH		0002
#define S_IXOTH		0001
#define S_ISUID		04000
#define S_ISGID		02000
#define S_ISVTX		01000

int	 lstat(const char *, struct stat *);
int	 chmod(const char *, mode_t);
int	 fchmod(int, mode_t);
mode_t	 umask(mode_t);
int	 mkdir(const char *, mode_t);
int	 mkstemp(char *);

/* open(2) flags beyond the CRT's. */
#define O_RDONLY	_O_RDONLY
#define O_WRONLY	_O_WRONLY
#define O_RDWR		_O_RDWR
#define O_APPEND	_O_APPEND
#define O_CREAT		_O_CREAT
#define O_TRUNC		_O_TRUNC
#define O_EXCL		_O_EXCL
#define O_NONBLOCK	0x10000
#define O_NOCTTY	0x20000
#define O_CLOEXEC	0x40000
#define O_NOFOLLOW	0x80000

int	 open(const char *, int, ...);

#define F_GETFD		1
#define F_SETFD		2
#define F_GETFL		3
#define F_SETFL		4
#define FD_CLOEXEC	1
int	 fcntl(int, int, ...);

#define HAVE_FLOCK
#define LOCK_SH		1
#define LOCK_EX		2
#define LOCK_NB		4
#define LOCK_UN		8
int	 flock(int, int);

/* Signals the CRT lacks. Numbers follow Linux for familiarity in logs. */
#define SIGHUP		1
#define SIGQUIT		3
#define SIGTRAP		5
#define SIGKILL		9
#define SIGUSR1		10
#define SIGUSR2		12
#define SIGPIPE		13
#define SIGALRM		14
#define SIGCHLD		17
#define SIGCONT		18
#define SIGSTOP		19
#define SIGTSTP		20
#define SIGTTIN		21
#define SIGTTOU		24
#define SIGWINCH	28
#undef NSIG
#define NSIG		32

typedef unsigned int sigset_t;
struct sigaction {
	void		(*sa_handler)(int);
	sigset_t	  sa_mask;
	int		  sa_flags;
};
#define SA_RESTART	0x1
#define SIG_BLOCK	0
#define SIG_UNBLOCK	1
#define SIG_SETMASK	2

int		 sigaction(int, const struct sigaction *, struct sigaction *);
int		 sigprocmask(int, const sigset_t *, sigset_t *);
int		 sigemptyset(sigset_t *);
int		 sigfillset(sigset_t *);
int		 sigaddset(sigset_t *, int);
int		 sigdelset(sigset_t *, int);
int		 kill(pid_t, int);
int		 killpg(pid_t, int);
const char	*strsignal(int);

/*
 * clang-cl does not define __GNUC__, so compat.h would discard tmux's
 * attributes (__packed, __dead, printflike). Clang supports them all; the
 * Windows headers are already in by this point.
 */
#if defined(__clang__) && !defined(__GNUC__)
#define __GNUC__	4
#define __GNUC_MINOR__	2
#endif

#endif /* WIN32_PLATFORM_H */
