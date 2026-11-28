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

/* POSIX functions with a direct Windows or CRT equivalent. */

#include <sys/types.h>
#include <sys/time.h>
#include <sys/utsname.h>

#include <ctype.h>
#include <fnmatch.h>
#include <langinfo.h>
#include <libgen.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "tmux.h"

char **environ;

static void
environ_init(void)
{
	environ = _environ;
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) __attribute__((used))
static void (*environ_init_p)(void) = environ_init;

int
setenv(const char *name, const char *value, int overwrite)
{
	if (name == NULL || *name == '\0' || strchr(name, '=') != NULL) {
		errno = EINVAL;
		return (-1);
	}
	if (!overwrite && getenv(name) != NULL)
		return (0);
	if (_putenv_s(name, value) != 0)
		return (-1);
	environ = _environ;
	return (0);
}

int
unsetenv(const char *name)
{
	if (name == NULL || *name == '\0' || strchr(name, '=') != NULL) {
		errno = EINVAL;
		return (-1);
	}
	if (_putenv_s(name, "") != 0)
		return (-1);
	environ = _environ;
	return (0);
}

int
clock_gettime(int clock, struct timespec *ts)
{
	static LARGE_INTEGER	freq;
	LARGE_INTEGER		now;

	if (clock == CLOCK_MONOTONIC) {
		if (freq.QuadPart == 0)
			QueryPerformanceFrequency(&freq);
		QueryPerformanceCounter(&now);
		ts->tv_sec = now.QuadPart / freq.QuadPart;
		ts->tv_nsec = (long)((now.QuadPart % freq.QuadPart) *
		    1000000000 / freq.QuadPart);
		return (0);
	}
	if (timespec_get(ts, TIME_UTC) != TIME_UTC) {
		errno = EINVAL;
		return (-1);
	}
	return (0);
}

int
gettimeofday(struct timeval *tv, void *tz)
{
	struct timespec	ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	tv->tv_sec = (long)ts.tv_sec;
	tv->tv_usec = ts.tv_nsec / 1000;
	return (0);
}

struct tm *
localtime_r(const time_t *t, struct tm *tm)
{
	if (localtime_s(tm, t) != 0)
		return (NULL);
	return (tm);
}

struct tm *
gmtime_r(const time_t *t, struct tm *tm)
{
	if (gmtime_s(tm, t) != 0)
		return (NULL);
	return (tm);
}

time_t
timegm(struct tm *tm)
{
	return (_mkgmtime(tm));
}

int
usleep(unsigned int usec)
{
	Sleep((usec + 999) / 1000);
	return (0);
}

unsigned int
sleep(unsigned int sec)
{
	Sleep(sec * 1000);
	return (0);
}

long
sysconf(int name)
{
	if (name == _SC_OPEN_MAX)
		return (8192);
	errno = EINVAL;
	return (-1);
}

int
getdtablesize(void)
{
	return (8192);
}

int
uname(struct utsname *u)
{
	SYSTEM_INFO	si;
	DWORD		size;
	OSVERSIONINFOW	vi;
	LONG		(WINAPI *rtl_get_version)(OSVERSIONINFOW *);
	const char	*machine;

	memset(u, 0, sizeof *u);
	strlcpy(u->sysname, "Windows", sizeof u->sysname);

	size = sizeof u->nodename;
	if (!GetComputerNameExA(ComputerNameDnsHostname, u->nodename, &size))
		strlcpy(u->nodename, "localhost", sizeof u->nodename);

	memset(&vi, 0, sizeof vi);
	vi.dwOSVersionInfoSize = sizeof vi;
	rtl_get_version = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
	    "RtlGetVersion");
	if (rtl_get_version != NULL && rtl_get_version(&vi) == 0) {
		snprintf(u->release, sizeof u->release, "%lu.%lu",
		    vi.dwMajorVersion, vi.dwMinorVersion);
		snprintf(u->version, sizeof u->version, "%lu", vi.dwBuildNumber);
	}

	GetNativeSystemInfo(&si);
	switch (si.wProcessorArchitecture) {
	case PROCESSOR_ARCHITECTURE_ARM64:
		machine = "arm64";
		break;
	case PROCESSOR_ARCHITECTURE_AMD64:
		machine = "x86_64";
		break;
	case PROCESSOR_ARCHITECTURE_INTEL:
		machine = "i686";
		break;
	default:
		machine = "unknown";
		break;
	}
	strlcpy(u->machine, machine, sizeof u->machine);
	return (0);
}

char *
nl_langinfo(nl_item item)
{
	static char	empty[] = "", utf8[] = "UTF-8";

	if (item == CODESET && GetConsoleOutputCP() == CP_UTF8)
		return (utf8);
	if (item == CODESET && ___lc_codepage_func() == CP_UTF8)
		return (utf8);
	return (empty);
}

static int
is_sep(char c)
{
	return (c == '/' || c == '\\');
}

char *
basename(char *path)
{
	static char	 dot[] = ".";
	char		*end, *start;

	if (path == NULL || *path == '\0')
		return (dot);
	end = path + strlen(path) - 1;
	while (end > path && is_sep(*end))
		*end-- = '\0';
	if (is_sep(*end))
		return (end);
	start = end;
	while (start > path && !is_sep(start[-1]) && start[-1] != ':')
		start--;
	return (start);
}

char *
dirname(char *path)
{
	static char	 dot[] = ".";
	char		*end;

	if (path == NULL || *path == '\0')
		return (dot);
	end = path + strlen(path) - 1;
	while (end > path && is_sep(*end))
		end--;
	while (end > path && !is_sep(*end))
		end--;
	if (!is_sep(*end))
		return (dot);
	while (end > path && is_sep(end[-1]))
		end--;
	if (end == path)
		end++;
	*end = '\0';
	return (path);
}

/*
 * fnmatch() after OpenBSD's, reduced to the flags tmux passes (0 and
 * FNM_CASEFOLD) plus FNM_NOESCAPE, FNM_PATHNAME and FNM_PERIOD.
 */
static int
fnmatch_fold(int c, int flags)
{
	if (flags & FNM_CASEFOLD)
		return (tolower((u_char)c));
	return (c);
}

static const char *
fnmatch_range(const char *pattern, char test, int flags)
{
	int	negate, ok;
	char	c, c2;

	negate = (*pattern == '!' || *pattern == '^');
	if (negate)
		pattern++;
	test = fnmatch_fold(test, flags);
	for (ok = 0; (c = *pattern++) != ']' || pattern == NULL;) {
		if (c == '\\' && !(flags & FNM_NOESCAPE))
			c = *pattern++;
		if (c == '\0')
			return (NULL);
		c = fnmatch_fold(c, flags);
		if (*pattern == '-' && (c2 = pattern[1]) != '\0' && c2 != ']') {
			pattern += 2;
			if (c2 == '\\' && !(flags & FNM_NOESCAPE))
				c2 = *pattern++;
			if (c2 == '\0')
				return (NULL);
			c2 = fnmatch_fold(c2, flags);
			if (c <= test && test <= c2)
				ok = 1;
		} else if (c == test)
			ok = 1;
	}
	return (ok == negate ? NULL : pattern);
}

int
fnmatch(const char *pattern, const char *string, int flags)
{
	const char	*stringstart = string;
	char		 c, test;

	for (;;) {
		switch (c = *pattern++) {
		case '\0':
			return (*string == '\0' ? 0 : FNM_NOMATCH);
		case '?':
			if (*string == '\0')
				return (FNM_NOMATCH);
			if (*string == '/' && (flags & FNM_PATHNAME))
				return (FNM_NOMATCH);
			if (*string == '.' && (flags & FNM_PERIOD) &&
			    (string == stringstart ||
			    ((flags & FNM_PATHNAME) && string[-1] == '/')))
				return (FNM_NOMATCH);
			string++;
			break;
		case '*':
			c = *pattern;
			while (c == '*')
				c = *++pattern;
			if (*string == '.' && (flags & FNM_PERIOD) &&
			    (string == stringstart ||
			    ((flags & FNM_PATHNAME) && string[-1] == '/')))
				return (FNM_NOMATCH);
			if (c == '\0') {
				if (flags & FNM_PATHNAME)
					return (strchr(string, '/') == NULL ?
					    0 : FNM_NOMATCH);
				return (0);
			}
			if (c == '/' && (flags & FNM_PATHNAME)) {
				if ((string = strchr(string, '/')) == NULL)
					return (FNM_NOMATCH);
				break;
			}
			while ((test = *string) != '\0') {
				if (fnmatch(pattern, string,
				    flags & ~FNM_PERIOD) == 0)
					return (0);
				if (test == '/' && (flags & FNM_PATHNAME))
					break;
				string++;
			}
			return (FNM_NOMATCH);
		case '[':
			if (*string == '\0')
				return (FNM_NOMATCH);
			if (*string == '/' && (flags & FNM_PATHNAME))
				return (FNM_NOMATCH);
			if ((pattern = fnmatch_range(pattern, *string,
			    flags)) == NULL)
				return (FNM_NOMATCH);
			string++;
			break;
		case '\\':
			if (!(flags & FNM_NOESCAPE)) {
				if ((c = *pattern++) == '\0') {
					c = '\\';
					pattern--;
				}
			}
			/* FALLTHROUGH */
		default:
			if (fnmatch_fold(c, flags) !=
			    fnmatch_fold(*string, flags))
				return (FNM_NOMATCH);
			string++;
			break;
		}
	}
}

int
sigemptyset(sigset_t *set)
{
	*set = 0;
	return (0);
}

int
sigfillset(sigset_t *set)
{
	*set = ~(sigset_t)0;
	return (0);
}

int
sigaddset(sigset_t *set, int sig)
{
	if (sig <= 0 || sig >= NSIG) {
		errno = EINVAL;
		return (-1);
	}
	*set |= 1U << sig;
	return (0);
}

int
sigdelset(sigset_t *set, int sig)
{
	if (sig <= 0 || sig >= NSIG) {
		errno = EINVAL;
		return (-1);
	}
	*set &= ~(1U << sig);
	return (0);
}

const char *
strsignal(int sig)
{
	static const char *names[NSIG] = {
		[SIGHUP] = "Hangup",
		[SIGINT] = "Interrupt",
		[SIGQUIT] = "Quit",
		[SIGILL] = "Illegal instruction",
		[SIGTRAP] = "Trace/BPT trap",
		[SIGABRT] = "Abort trap",
		[SIGFPE] = "Floating point exception",
		[SIGKILL] = "Killed",
		[SIGUSR1] = "User defined signal 1",
		[SIGSEGV] = "Segmentation fault",
		[SIGUSR2] = "User defined signal 2",
		[SIGPIPE] = "Broken pipe",
		[SIGALRM] = "Alarm clock",
		[SIGTERM] = "Terminated",
		[SIGCHLD] = "Child exited",
		[SIGCONT] = "Continued",
		[SIGSTOP] = "Suspended (signal)",
		[SIGTSTP] = "Suspended",
		[SIGTTIN] = "Stopped (tty input)",
		[SIGTTOU] = "Stopped (tty output)",
		[SIGWINCH] = "Window size changes",
	};

	if (sig > 0 && sig < NSIG && names[sig] != NULL)
		return (names[sig]);
	return ("Unknown signal");
}

int
open(const char *path, int flags, ...)
{
	va_list	ap;
	int	mode = 0, crtflags, fd;

	if (flags & O_CREAT) {
		va_start(ap, flags);
		mode = va_arg(ap, int);
		va_end(ap);
	}
	crtflags = (flags & ~(O_NONBLOCK|O_NOCTTY|O_CLOEXEC|O_NOFOLLOW)) |
	    _O_BINARY;
	if (flags & O_CLOEXEC)
		crtflags |= _O_NOINHERIT;
	if (strcmp(path, "/dev/null") == 0)
		path = "NUL";
	fd = _open(path, crtflags, (mode & S_IWUSR) ? _S_IREAD|_S_IWRITE :
	    _S_IREAD);
	return (fd);
}

int
pipe(int fds[2])
{
	return (_pipe(fds, 65536, _O_BINARY|_O_NOINHERIT));
}

ssize_t
readv(int fd, const struct iovec *iov, int iovcnt)
{
	ssize_t	n, total = 0;
	int	i;

	for (i = 0; i < iovcnt; i++) {
		n = read(fd, iov[i].iov_base, iov[i].iov_len);
		if (n == -1)
			return (total == 0 ? -1 : total);
		total += n;
		if ((size_t)n != iov[i].iov_len)
			break;
	}
	return (total);
}

ssize_t
writev(int fd, const struct iovec *iov, int iovcnt)
{
	ssize_t	n, total = 0;
	int	i;

	for (i = 0; i < iovcnt; i++) {
		n = write(fd, iov[i].iov_base, iov[i].iov_len);
		if (n == -1)
			return (total == 0 ? -1 : total);
		total += n;
		if ((size_t)n != iov[i].iov_len)
			break;
	}
	return (total);
}

char *
realpath(const char *path, char *resolved)
{
	char	buf[PATH_MAX];
	DWORD	n;

	n = GetFullPathNameA(path, sizeof buf, buf, NULL);
	if (n == 0 || n >= sizeof buf) {
		errno = (n == 0) ? ENOENT : ENAMETOOLONG;
		return (NULL);
	}
	if (GetFileAttributesA(buf) == INVALID_FILE_ATTRIBUTES) {
		errno = ENOENT;
		return (NULL);
	}
	if (resolved == NULL)
		return (strdup(buf));
	strlcpy(resolved, buf, PATH_MAX);
	return (resolved);
}

char *
ctime_r(const time_t *t, char *buf)
{
	if (ctime_s(buf, 26, t) != 0)
		return (NULL);
	return (buf);
}

int
getpagesize(void)
{
	SYSTEM_INFO	si;

	GetSystemInfo(&si);
	return (si.dwPageSize);
}

int
lstat(const char *path, struct stat *sb)
{
	return (stat(path, sb));
}

int
mkstemp(char *template)
{
	size_t	len = strlen(template) + 1;
	int	fd;

	if (_mktemp_s(template, len) != 0)
		return (-1);
	fd = _open(template, _O_RDWR|_O_CREAT|_O_EXCL|_O_BINARY,
	    _S_IREAD|_S_IWRITE);
	return (fd);
}
