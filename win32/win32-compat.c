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
#ifdef _DEBUG
#include <crtdbg.h>
#endif
#include <unistd.h>

#include "tmux.h"
#include "win32.h"

#include <winioctl.h>

char **environ;

/*
 * Process setup before main. A CRT call given a bad argument (a closed fd,
 * an unknown strftime conversion) returns an error with errno set, as POSIX
 * does, instead of terminating the process. Debug CRT reports go to stderr,
 * never a message box.
 */
static int
locale_unset(const char *name)
{
	const char	*value = getenv(name);

	return (value == NULL || *value == '\0');
}

/*
 * The stand-in for a program that could not be started exits at once. Its
 * command line is built by win32-process.c, each argument quoted.
 */
static void
compat_exec_failed(void)
{
	const wchar_t	*line = GetCommandLineW();
	const wchar_t	*tail = L" \"" WIN32_EXEC_FAILED L"\"";
	size_t		 n = wcslen(line), t = wcslen(tail);

	if (n > t && wcscmp(line + n - t, tail) == 0)
		ExitProcess(1);
}

/* Set LOCALAPPDATA from the user's profile directory. */
static void
compat_local_app_data(void)
{
	const char	*profile;
	char		 dir[PATH_MAX];

	if ((profile = win32_profile_dir()) == NULL)
		return;
	snprintf(dir, sizeof dir, "%s/AppData/Local", profile);
	setenv("LOCALAPPDATA", dir, 1);
}

static void
compat_init(void)
{
	PROCESS_POWER_THROTTLING_STATE	throttle;
	char				*path;

	environ = _environ;
	_set_invalid_parameter_handler(win32_ignore_parameter);
	compat_exec_failed();
	/*
	 * Opt out of power throttling (EcoQoS): Windows slows background
	 * processes such as the detached server, which made it sluggish
	 * (ref-nelson 573a8009).
	 */
	memset(&throttle, 0, sizeof throttle);
	throttle.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	throttle.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
	throttle.StateMask = 0;
	SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling,
	    &throttle, sizeof throttle);
	/*
	 * Windows has no locale variables, but its consoles are UTF-8 (the
	 * client proxy sets the code page), so say so where tmux looks.
	 */
	if (locale_unset("LC_ALL") && locale_unset("LC_CTYPE") &&
	    locale_unset("LANG"))
		setenv("LANG", "C.UTF-8", 1);
	/*
	 * Nor does a Windows console set TERM, and without it tmux loads no
	 * terminal description. Windows Terminal and conhost are xterm-like.
	 */
	if (getenv("TERM") == NULL || *getenv("TERM") == '\0')
		setenv("TERM", "xterm-256color", 1);
	/*
	 * The socket directory is under LOCALAPPDATA (TMUX_SOCK), standing in
	 * for /tmp, which needs no environment: so a client run with a
	 * cleared environment (env -i) still finds its server.
	 */
	if (getenv("LOCALAPPDATA") == NULL)
		compat_local_app_data();
	/*
	 * Windows spells it Path, but tmux finds PATH by exact name (spawn.c
	 * would give the pane _PATH_DEFPATH). Setting it renames the entry.
	 */
	if ((path = getenv("PATH")) != NULL) {
		path = xstrdup(path);
		setenv("PATH", path, 1);
		free(path);
	}
	win32_grant_self_query();
	/* Unix has no text mode: no CRLF translation on the standard fds. */
	_setmode(STDIN_FILENO, _O_BINARY);
	_setmode(STDOUT_FILENO, _O_BINARY);
	_setmode(STDERR_FILENO, _O_BINARY);
#ifdef _DEBUG
	_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
	_CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) __attribute__((used))
static void (*compat_init_p)(void) = compat_init;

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

/*
 * Broken-down UTC time for any time whose year fits an int, as glibc
 * gives; the CRT stops at the year 3000. Proleptic Gregorian calendar.
 */
static struct tm *
time_civil(long long t, struct tm *tm)
{
	long long	days, secs, era, doe, yoe, y, doy, mp, d, m;

	days = t / 86400;
	secs = t % 86400;
	if (secs < 0) {
		secs += 86400;
		days--;
	}
	days += 719468;
	era = (days >= 0 ? days : days - 146096) / 146097;
	doe = days - era * 146097;
	yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	y = yoe + era * 400;
	doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	mp = (5 * doy + 2) / 153;
	d = doy - (153 * mp + 2) / 5 + 1;
	m = mp < 10 ? mp + 3 : mp - 9;
	if (m <= 2)
		y++;
	if (y - 1900 > INT_MAX || y - 1900 < INT_MIN)
		return (NULL);

	memset(tm, 0, sizeof *tm);
	tm->tm_year = (int)(y - 1900);
	tm->tm_mon = (int)(m - 1);
	tm->tm_mday = (int)d;
	tm->tm_hour = (int)(secs / 3600);
	tm->tm_min = (int)(secs / 60 % 60);
	tm->tm_sec = (int)(secs % 60);
	tm->tm_wday = (int)(((days - 719468) % 7 + 11) % 7);
	tm->tm_yday = (int)(doy >= 306 ? doy - 306 : doy + 59 +
	    ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0));
	return (tm);
}

struct tm *
localtime_r(const time_t *t, struct tm *tm)
{
	long	bias;

	if (localtime_s(tm, t) == 0)
		return (tm);
	/* Out of the CRT's range: the standard offset, without DST. */
	_get_timezone(&bias);
	return (time_civil((long long)*t - bias, tm));
}

struct tm *
gmtime_r(const time_t *t, struct tm *tm)
{
	if (gmtime_s(tm, t) == 0)
		return (tm);
	return (time_civil((long long)*t, tm));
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

/*
 * Opened with CreateFile rather than _open, to share delete access: a file
 * can then be unlinked while open, as on Unix (the server removes its lock
 * file that way, server.c).
 */
int
open(const char *path, int flags, ...)
{
	SECURITY_ATTRIBUTES	 sa;
	va_list			 ap;
	HANDLE			 h;
	DWORD			 access, disposition, attributes;
	int			 mode = 0, crtflags = 0, fd;
	char			 buf[PATH_MAX];

	if (flags & O_CREAT) {
		va_start(ap, flags);
		mode = va_arg(ap, int);
		va_end(ap);
	}
	switch (flags & (O_RDONLY|O_WRONLY|O_RDWR)) {
	case O_WRONLY:
		access = GENERIC_WRITE;
		break;
	case O_RDWR:
		access = GENERIC_READ|GENERIC_WRITE;
		break;
	default:
		access = GENERIC_READ;
		crtflags |= _O_RDONLY;
		break;
	}
	if ((flags & (O_CREAT|O_EXCL)) == (O_CREAT|O_EXCL))
		disposition = CREATE_NEW;
	else if ((flags & (O_CREAT|O_TRUNC)) == (O_CREAT|O_TRUNC))
		disposition = CREATE_ALWAYS;
	else if (flags & O_CREAT)
		disposition = OPEN_ALWAYS;
	else if (flags & O_TRUNC)
		disposition = TRUNCATE_EXISTING;
	else
		disposition = OPEN_EXISTING;
	attributes = FILE_ATTRIBUTE_NORMAL;
	if ((flags & O_CREAT) && (~mode & S_IWUSR))
		attributes = FILE_ATTRIBUTE_READONLY;
	if (flags & O_APPEND)
		crtflags |= _O_APPEND;

	memset(&sa, 0, sizeof sa);
	sa.nLength = sizeof sa;
	sa.bInheritHandle = (~flags & O_CLOEXEC) != 0;

	path = win32_path(path, buf, sizeof buf);
	h = CreateFileA(path, access,
	    FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE, &sa,
	    disposition, attributes, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		win32_set_errno_win();
		return (-1);
	}
	if ((fd = _open_osfhandle((intptr_t)h, crtflags)) == -1) {
		CloseHandle(h);
		return (-1);
	}
	_setmode(fd, _O_BINARY);
	return (win32_fd_crt(fd));
}

int
pipe(int fds[2])
{
	if (_pipe(fds, 65536, _O_BINARY|_O_NOINHERIT) != 0)
		return (-1);
	fds[0] = win32_fd_crt(fds[0]);
	fds[1] = win32_fd_crt(fds[1]);
	return (0);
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

/* Paths use forward slashes, as tmux joins them with '/'. */
void
win32_slashes(char *path)
{
	for (; *path != '\0'; path++) {
		if (*path == '\\')
			*path = '/';
	}
}

/* A drive (C:/ or C:\) or UNC (//server or \\server) absolute path. */
int
win32_path_absolute(const char *path)
{
	/* An MSYS-style path with one leading slash (win32-path.c). */
	if (path[0] == '/')
		return (1);
	if (isalpha((u_char)path[0]) && path[1] == ':' &&
	    (path[2] == '/' || path[2] == '\\'))
		return (1);
	if ((path[0] == '/' || path[0] == '\\') &&
	    (path[1] == '/' || path[1] == '\\'))
		return (1);
	return (0);
}

char *
getcwd(char *buf, size_t size)
{
	const char	*cwd;

	if ((cwd = win32_path_cwd()) != NULL) {
		if (strlcpy(buf, cwd, size) >= size) {
			errno = ERANGE;
			return (NULL);
		}
		return (buf);
	}
	if (_getcwd(buf, (int)size) == NULL)
		return (NULL);
	win32_slashes(buf);
	return (buf);
}

/*
 * Can the program be started? An app execution alias (how Store apps such
 * as pwsh are on PATH) exists even when its package is gone; it names its
 * target, which must exist. The reparse data after the version is NUL
 * separated: package, app ID, target. Starting the program to find out
 * would cost a packaged app's slow process creation on every command.
 */
static int
compat_can_start(const char *path)
{
	static DWORD	 buf[MAXIMUM_REPARSE_DATA_BUFFER_SIZE / sizeof(DWORD)];
	HANDLE		 h;
	DWORD		 n, attributes;
	wchar_t		*s, *end;
	u_int		 i;

	attributes = GetFileAttributesA(path);
	if (attributes == INVALID_FILE_ATTRIBUTES)
		return (0);
	if (~attributes & FILE_ATTRIBUTE_REPARSE_POINT)
		return (1);
	h = CreateFileA(path, 0, FILE_SHARE_READ|FILE_SHARE_WRITE|
	    FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
	    FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return (0);
	if (!DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0, buf,
	    sizeof buf, &n, NULL)) {
		CloseHandle(h);
		return (0);
	}
	CloseHandle(h);
	if (buf[0] != IO_REPARSE_TAG_APPEXECLINK)
		return (1);
	/* Tag, length and reserved, then the version. */
	s = (wchar_t *)&buf[3];
	end = (wchar_t *)((char *)buf + n);
	for (i = 0; i < 2 && s < end; i++)
		s += wcsnlen(s, end - s) + 1;
	if (s >= end || wcsnlen(s, end - s) == (size_t)(end - s))
		return (0);
	return (GetFileAttributesW(s) != INVALID_FILE_ATTRIBUTES);
}

/*
 * The pane shell when $SHELL is unset or unusable, standing in for the
 * passwd login shell: pwsh, else Windows PowerShell, else %COMSPEC%; the
 * first that is found and can be started.
 */
const char *
win32_login_shell(void)
{
	static char	 shell[MAX_PATH];
	const char	*names[] = { "pwsh.exe", "powershell.exe" }, *comspec;
	const char	*path;
	u_int		 i;

	if (*shell != '\0')
		return (shell);
	/* Only PATH: with no path SearchPath also tries the current directory. */
	path = getenv("PATH");
	for (i = 0; i < nitems(names); i++) {
		if (path != NULL && SearchPathA(path, names[i], NULL,
		    sizeof shell, shell, NULL) != 0 && compat_can_start(shell))
			break;
	}
	if (i == nitems(names)) {
		if ((comspec = getenv("COMSPEC")) != NULL)
			strlcpy(shell, comspec, sizeof shell);
		else
			strlcpy(shell, "C:\\Windows\\System32\\cmd.exe",
			    sizeof shell);
	}
	win32_slashes(shell);
	return (shell);
}

char *
realpath(const char *path, char *resolved)
{
	char	buf[PATH_MAX], native[PATH_MAX];
	DWORD	n;

	path = win32_path(path, native, sizeof native);
	n = GetFullPathNameA(path, sizeof buf, buf, NULL);
	if (n == 0 || n >= sizeof buf) {
		errno = (n == 0) ? ENOENT : ENAMETOOLONG;
		return (NULL);
	}
	if (GetFileAttributesA(buf) == INVALID_FILE_ATTRIBUTES) {
		errno = ENOENT;
		return (NULL);
	}
	win32_slashes(buf);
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


/*
 * The X's are filled in on a translated copy and copied back, so the
 * caller's (possibly MSYS-style) name still names the file.
 */
int
mkstemp(char *template)
{
	char		 buf[PATH_MAX];
	const char	*native;
	size_t		 len = strlen(template), nlen;
	int		 fd;

	native = win32_path(template, buf, sizeof buf);
	if (native != buf)
		strlcpy(buf, template, sizeof buf);
	nlen = strlen(buf);
	if (_mktemp_s(buf, nlen + 1) != 0)
		return (-1);
	fd = _open(buf, _O_RDWR|_O_CREAT|_O_EXCL|_O_BINARY,
	    _S_IREAD|_S_IWRITE);
	if (fd != -1 && nlen >= 6 && len >= 6)
		memcpy(template + len - 6, buf + nlen - 6, 6);
	return (win32_fd_crt(fd));
}

int
chdir(const char *path)
{
	char	buf[PATH_MAX];

	return (_chdir(win32_path(path, buf, sizeof buf)));
}

int
unlink(const char *path)
{
	char	buf[PATH_MAX];

	return (_unlink(win32_path(path, buf, sizeof buf)));
}

int
rmdir(const char *path)
{
	char	buf[PATH_MAX];

	return (_rmdir(win32_path(path, buf, sizeof buf)));
}

#undef setvbuf
int
win32_setvbuf(FILE *f, char *buf, int mode, size_t size)
{
	if (mode == _IOLBF)
		return (setvbuf(f, NULL, _IONBF, 0));
	if (mode == _IOFBF && size < 2)
		size = BUFSIZ;
	return (setvbuf(f, buf, mode, size));
}

/*
 * The CRT's access takes only F_OK, W_OK and R_OK. For X_OK a program
 * named without its .exe (/bin/sh) counts, as CreateProcess finds it.
 */
int
access(const char *path, int mode)
{
	char	buf[PATH_MAX], exe[PATH_MAX];

	path = win32_path(path, buf, sizeof buf);
	if (_access(path, mode & (W_OK|R_OK)) == 0)
		return (0);
	if (~mode & X_OK)
		return (-1);
	snprintf(exe, sizeof exe, "%s.exe", path);
	return (_access(exe, mode & (W_OK|R_OK)));
}

#undef fopen
FILE *
win32_fopen(const char *path, const char *mode)
{
	char	buf[PATH_MAX], m[16];
	FILE	*f;

	strlcpy(m, mode, sizeof m);
	if (strchr(m, 'b') == NULL)
		strlcat(m, "b", sizeof m);
	f = fopen(win32_path(path, buf, sizeof buf), m);
	if (f != NULL && win32_fd_is_socket(_fileno(f))) {
		/* stdio's descriptor cannot be renumbered (win32-fd.c). */
		fclose(f);
		errno = EMFILE;
		return (NULL);
	}
	return (f);
}

/*
 * There is no pty master device; spawn.c and job.c open pseudoconsoles
 * directly (win32-pty.c). The value is never used, as in compat's own
 * getptmfd for systems without one.
 */
int
getptmfd(void)
{
	return (INT_MAX);
}

/*
 * Children inherit only the handles win32_spawn lists, so there is nothing
 * to close.
 */
void
closefrom(int lowfd)
{
}

/*
 * glibc's padding and case flags on one conversion's text: - drops the
 * padding of a number, _ pads it with spaces, 0 with zeros, ^ upper-cases,
 * # swaps case (upper for names, lower for %p and %Z).
 */
static void
strftime_flag(char *text, int flag, int conv)
{
	static const char	 numeric[] = "CdegGHIjklmMsSuUVwWyY";
	char			*cp;
	size_t			 i;

	if (strchr(numeric, conv) != NULL) {
		cp = text;
		while ((*cp == '0' || *cp == ' ') && cp[1] != '\0')
			cp++;
		for (i = 0; flag != '-' && text + i < cp; i++)
			text[i] = (flag == '0') ? '0' : ' ';
		if (flag == '-')
			memmove(text, cp, strlen(cp) + 1);
		return;
	}
	if (flag == '^' || (flag == '#' && strchr("aAbBh", conv) != NULL)) {
		for (cp = text; *cp != '\0'; cp++)
			*cp = toupper((u_char)*cp);
	} else if (flag == '#' && (conv == 'p' || conv == 'Z')) {
		for (cp = text; *cp != '\0'; cp++)
			*cp = tolower((u_char)*cp);
	}
}

#undef strftime
size_t
win32_strftime(char *s, size_t max, const char *fmt, const struct tm *tm)
{
	static const char	 known[] = "aAbBcCdDeFgGhHIjmMnprRStTuUVwWxXyYzZ%";
	struct tm		 copy;
	char			*out, one[4], text[128], *tp;
	const char		*cp;
	size_t			 len = 0, size, n;
	int			 hour, flag;

	/* Each conversion grows to at most this much. */
	size = strlen(fmt) * 4 + 64;
	out = xmalloc(size);
	for (cp = fmt; *cp != '\0'; cp++) {
		if (len + 32 >= size) {
			size *= 2;
			out = xrealloc(out, size);
		}
		if (*cp != '%') {
			out[len++] = *cp;
			continue;
		}
		if (cp[1] == '\0') {
			memcpy(out + len, "%%", 2);
			len += 2;
			continue;
		}
		cp++;
		flag = 0;
		if (strchr("-_0^#", *cp) != NULL && cp[1] != '\0')
			flag = *cp++;
		if ((*cp == 'E' || *cp == 'O') && cp[1] != '\0')
			cp++;
		if (flag != 0 && *cp != '%') {
			snprintf(one, sizeof one, "%%%c", *cp);
			if (win32_strftime(text, sizeof text, one, tm) == 0)
				*text = '\0';
			strftime_flag(text, flag, *cp);
			for (tp = text; *tp != '\0'; tp++) {
				if (len + 32 >= size) {
					size *= 2;
					out = xrealloc(out, size);
				}
				if (*tp == '%')
					out[len++] = '%';
				out[len++] = *tp;
			}
			continue;
		}
		hour = tm->tm_hour % 12 == 0 ? 12 : tm->tm_hour % 12;
		switch (*cp) {
		case 's':
			copy = *tm;
			len += snprintf(out + len, size - len, "%lld",
			    (long long)mktime(&copy));
			break;
		case 'k':
			len += snprintf(out + len, size - len, "%2d",
			    tm->tm_hour);
			break;
		case 'l':
			len += snprintf(out + len, size - len, "%2d", hour);
			break;
		case 'P':
			len += snprintf(out + len, size - len, "%s",
			    tm->tm_hour < 12 ? "am" : "pm");
			break;
		default:
			if (strchr(known, *cp) != NULL) {
				out[len++] = '%';
				out[len++] = *cp;
			} else {
				memcpy(out + len, "%%", 2);
				len += 2;
				out[len++] = *cp;
			}
			break;
		}
	}
	out[len] = '\0';
	n = strftime(s, max, out, tm);
	free(out);
	return (n);
}

static void
qsort_merge(char *base, char *tmp, size_t n, size_t size,
    int (*cmp)(const void *, const void *))
{
	size_t	 half, i, j, k;
	char	*a, *b;

	if (n < 2)
		return;
	if (n <= 8) {
		/* Insertion sort: stable, and cheap for short runs. */
		for (i = 1; i < n; i++) {
			memcpy(tmp, base + i * size, size);
			for (j = i; j > 0 &&
			    cmp(base + (j - 1) * size, tmp) > 0; j--)
				memcpy(base + j * size, base + (j - 1) * size, size);
			memcpy(base + j * size, tmp, size);
		}
		return;
	}
	half = n / 2;
	qsort_merge(base, tmp, half, size, cmp);
	qsort_merge(base + half * size, tmp, n - half, size, cmp);

	memcpy(tmp, base, half * size);
	a = tmp;
	b = base + half * size;
	i = 0;
	j = half;
	k = 0;
	while (i < half && j < n) {
		/* Ties take the left run first, which keeps the sort stable. */
		if (cmp(b, a) < 0) {
			memmove(base + k * size, b, size);
			b += size;
			j++;
		} else {
			memcpy(base + k * size, a, size);
			a += size;
			i++;
		}
		k++;
	}
	if (i < half)
		memcpy(base + k * size, a, (half - i) * size);
}

#undef qsort
void
win32_qsort(void *base, size_t n, size_t size,
    int (*cmp)(const void *, const void *))
{
	char	*tmp;

	if (n < 2 || size == 0)
		return;
	tmp = xmalloc((n / 2 + 1) * size);
	qsort_merge(base, tmp, n, size, cmp);
	free(tmp);
}
