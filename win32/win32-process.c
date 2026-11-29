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
 * Child processes. There is no fork: each upstream fork-then-exec site
 * becomes one call to win32_spawn, a posix_spawn-style wrapper around
 * CreateProcessW carrying what the child would have set up (cwd,
 * environment, standard handles). Every child gets its own job object, the
 * analog of its own process group. Exits are watched from the thread pool
 * and reported as SIGCHLD with Unix wait statuses.
 */

#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <tlhelp32.h>
#include <unistd.h>

#include "tmux.h"
#include "win32.h"

struct child {
	pid_t		 pid;
	HANDLE		 process;
	HANDLE		 job;
	HANDLE		 wait;
	int		 exited;
	int		 status;
	int		 signo;		/* set when we terminated it */
	void		(*on_exit)(void *);
	void		*on_exit_arg;
	struct child	*next;
};

static struct child	*children;
static SRWLOCK		 child_lock = SRWLOCK_INIT;

/* Unix wait status for a Windows exit code. */
static int
process_status(DWORD code, int signo)
{
	/* Only if the termination ended it, not an exit just before. */
	if (signo != 0 && code == (DWORD)(128 + signo))
		return (signo & 0x7f);
	switch (code) {
	case STATUS_ACCESS_VIOLATION:
	case STATUS_STACK_OVERFLOW:
		return (SIGSEGV);
	case STATUS_ILLEGAL_INSTRUCTION:
	case STATUS_PRIVILEGED_INSTRUCTION:
		return (SIGILL);
	case STATUS_FLOAT_DIVIDE_BY_ZERO:
	case STATUS_INTEGER_DIVIDE_BY_ZERO:
		return (SIGFPE);
	case STATUS_CONTROL_C_EXIT:
		return (SIGINT);
	}
	if (code >= 0xc0000000)
		return (SIGABRT);
	return ((code & 0xff) << 8);
}

static void CALLBACK
process_exited(void *arg, BOOLEAN timedout)
{
	struct child	*c = arg;
	DWORD		 code = 0;

	GetExitCodeProcess(c->process, &code);
	AcquireSRWLockExclusive(&child_lock);
	c->status = process_status(code, c->signo);
	c->exited = 1;
	ReleaseSRWLockExclusive(&child_lock);
	if (c->on_exit != NULL)
		c->on_exit(c->on_exit_arg);
	win32_signal_deliver(SIGCHLD);
}

static struct child *
process_find(pid_t pid)
{
	struct child	*c;

	for (c = children; c != NULL; c = c->next) {
		if (c->pid == pid)
			return (c);
	}
	return (NULL);
}

/*
 * Is the child still running? Asked of its own handle, so a pid reused
 * after it is reaped is never mistaken for it.
 */
int
win32_child_running(pid_t pid)
{
	struct child	*c;
	int		 running = 0;

	AcquireSRWLockShared(&child_lock);
	if ((c = process_find(pid)) != NULL && !c->exited)
		running = (WaitForSingleObject(c->process, 0) == WAIT_TIMEOUT);
	ReleaseSRWLockShared(&child_lock);
	return (running);
}

pid_t
waitpid(pid_t pid, int *status, int options)
{
	struct child	*c, **cp;
	HANDLE		 handles[MAXIMUM_WAIT_OBJECTS];
	DWORD		 n;
	int		 any;

	for (;;) {
		any = 0;
		n = 0;
		AcquireSRWLockExclusive(&child_lock);
		for (cp = &children; (c = *cp) != NULL; cp = &c->next) {
			if (pid > 0 && c->pid != pid)
				continue;
			any = 1;
			if (c->exited)
				break;
			if (n < nitems(handles))
				handles[n++] = c->process;
		}
		if (c != NULL)
			*cp = c->next;
		ReleaseSRWLockExclusive(&child_lock);

		if (c != NULL) {
			pid = c->pid;
			if (status != NULL)
				*status = c->status;
			UnregisterWaitEx(c->wait, INVALID_HANDLE_VALUE);
			CloseHandle(c->process);
			if (c->job != NULL)
				CloseHandle(c->job);
			free(c);
			return (pid);
		}
		if (!any) {
			errno = ECHILD;
			return (-1);
		}
		if (options & WNOHANG)
			return (0);
		WaitForMultipleObjects(n, handles, FALSE, INFINITE);
		/* Let the exit callback record the status. */
		Sleep(1);
	}
}

static int
process_terminating(int signo)
{
	switch (signo) {
	case SIGHUP:
	case SIGINT:
	case SIGQUIT:
	case SIGKILL:
	case SIGTERM:
	case SIGUSR1:
	case SIGUSR2:
	case SIGALRM:
	case SIGPIPE:
		return (1);
	}
	return (0);
}

/*
 * kill(2). Signals to this process are delivered through the event loop.
 * Another process cannot be sent a signal: terminating signals end it (and
 * a child's wait status then shows the signal), the rest are ignored. A
 * child of ours ends with its job object: without exec, the program a shell
 * was told to exec runs as that shell's child, not in its place.
 */
int
kill(pid_t pid, int signo)
{
	struct child	*c;
	HANDLE		 h, job = NULL;
	DWORD		 code;
	BOOL		 ok;

	if (pid == 0 || pid < -1)
		return (killpg(pid == 0 ? getpid() : -pid, signo));
	if (pid == -1 || signo < 0 || signo >= NSIG) {
		errno = EINVAL;
		return (-1);
	}
	if (pid == getpid()) {
		if (signo != 0)
			win32_signal_deliver(signo);
		return (0);
	}

	h = OpenProcess(PROCESS_TERMINATE|PROCESS_QUERY_LIMITED_INFORMATION,
	    FALSE, pid);
	if (h == NULL) {
		errno = (GetLastError() == ERROR_ACCESS_DENIED) ? EPERM : ESRCH;
		return (-1);
	}
	if (!GetExitCodeProcess(h, &code) || code != STILL_ACTIVE) {
		CloseHandle(h);
		errno = ESRCH;
		return (-1);
	}
	if (signo != 0 && process_terminating(signo)) {
		AcquireSRWLockExclusive(&child_lock);
		if ((c = process_find(pid)) != NULL) {
			job = c->job;
			if (c->signo == 0)
				c->signo = signo;
		}
		ReleaseSRWLockExclusive(&child_lock);
		if (job != NULL)
			ok = TerminateJobObject(job, 128 + signo);
		else
			ok = TerminateProcess(h, 128 + signo);
		if (!ok) {
			win32_set_errno_win();
			CloseHandle(h);
			return (-1);
		}
	}
	CloseHandle(h);
	return (0);
}

/* A process group is a child's job object: end the whole tree. */
int
killpg(pid_t pgrp, int signo)
{
	struct child	*c;
	HANDLE		 job = NULL;

	if (pgrp == getpid())
		return (kill(pgrp, signo));
	AcquireSRWLockExclusive(&child_lock);
	if ((c = process_find(pgrp)) != NULL) {
		job = c->job;
		if (process_terminating(signo) && c->signo == 0)
			c->signo = signo;
	}
	ReleaseSRWLockExclusive(&child_lock);
	if (job == NULL)
		return (kill(pgrp, signo));
	if (signo != 0 && process_terminating(signo) &&
	    !TerminateJobObject(job, 128 + signo)) {
		win32_set_errno_win();
		return (-1);
	}
	return (0);
}

pid_t
getppid(void)
{
	PROCESSENTRY32W	pe;
	HANDLE		snap;
	DWORD		self = GetCurrentProcessId();
	pid_t		ppid = 1;

	snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE)
		return (ppid);
	pe.dwSize = sizeof pe;
	if (Process32FirstW(snap, &pe)) {
		do {
			if (pe.th32ProcessID == self) {
				ppid = pe.th32ParentProcessID;
				break;
			}
		} while (Process32NextW(snap, &pe));
	}
	CloseHandle(snap);
	return (ppid);
}

int
setpgid(pid_t pid, pid_t pgid)
{
	/* Every child is created in its own job, its group. */
	return (0);
}

static wchar_t *
process_wide(const char *s)
{
	wchar_t	*w;
	int	 n;

	n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
	if (n <= 0)
		n = 1;
	w = xcalloc(n, sizeof *w);
	MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
	return (w);
}

/* A pointer into a mapped image for an RVA, or NULL if outside it. */
static void *
process_rva(u_char *base, DWORD size, IMAGE_SECTION_HEADER *sec,
    DWORD nsec, DWORD rva)
{
	DWORD	i, off;

	for (i = 0; i < nsec; i++) {
		if (rva < sec[i].VirtualAddress ||
		    rva >= sec[i].VirtualAddress + sec[i].SizeOfRawData)
			continue;
		off = rva - sec[i].VirtualAddress + sec[i].PointerToRawData;
		if (off >= size)
			return (NULL);
		return (base + off);
	}
	return (NULL);
}

/*
 * Is this one of Git's launchers (bin/sh.exe, bin/bash.exe)? They are native
 * but pass their command line as is to the MSYS program of the same name in
 * usr/bin.
 */
static int
process_is_msys_launcher(const char *file)
{
	char		 path[PATH_MAX];
	const char	*name, *dir;

	for (name = file + strlen(file); name > file; name--) {
		if (name[-1] == '/' || name[-1] == '\\')
			break;
	}
	if (name - file < 5)
		return (0);
	dir = name - 4;
	if (strncasecmp(dir, "bin", 3) != 0 ||
	    (dir[-1] != '/' && dir[-1] != '\\'))
		return (0);
	if (snprintf(path, sizeof path, "%.*susr/bin/%s", (int)(dir - file),
	    file, name) >= (int)sizeof path)
		return (0);
	return (win32_is_cygwin_program(path));
}

/*
 * Does the program link the MSYS or Cygwin runtime, or launch one that does?
 * Such a program splits its command line by Cygwin's rules, not the CRT's:
 * inside double quotes "\\" is one backslash wherever it is. Found from the
 * PE import table.
 */
int
win32_is_cygwin_program(const char *file)
{
	static char		 last[PATH_MAX];
	static int		 last_result;
	HANDLE			 h, map = NULL;
	u_char			*base = NULL, *nt;
	IMAGE_SECTION_HEADER	*sec;
	IMAGE_DATA_DIRECTORY	*dir;
	IMAGE_IMPORT_DESCRIPTOR	*imp;
	DWORD			 nsec, size, off;
	WORD			 magic;
	int			 result = 0;

	if (strcmp(file, last) == 0)
		return (last_result);
	h = CreateFileA(file, GENERIC_READ, FILE_SHARE_READ|FILE_SHARE_DELETE,
	    NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return (0);
	size = GetFileSize(h, NULL);
	map = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
	if (map != NULL)
		base = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
	if (base == NULL || size < sizeof(IMAGE_DOS_HEADER))
		goto out;
	off = ((IMAGE_DOS_HEADER *)base)->e_lfanew;
	if (off > size - sizeof(IMAGE_NT_HEADERS64) ||
	    *(DWORD *)(base + off) != IMAGE_NT_SIGNATURE)
		goto out;
	nt = base + off;
	magic = ((IMAGE_NT_HEADERS32 *)nt)->OptionalHeader.Magic;
	if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
		dir = &((IMAGE_NT_HEADERS64 *)nt)->OptionalHeader.DataDirectory[
		    IMAGE_DIRECTORY_ENTRY_IMPORT];
	else
		dir = &((IMAGE_NT_HEADERS32 *)nt)->OptionalHeader.DataDirectory[
		    IMAGE_DIRECTORY_ENTRY_IMPORT];
	nsec = ((IMAGE_NT_HEADERS32 *)nt)->FileHeader.NumberOfSections;
	sec = (IMAGE_SECTION_HEADER *)(nt + sizeof(DWORD) +
	    sizeof(IMAGE_FILE_HEADER) +
	    ((IMAGE_NT_HEADERS32 *)nt)->FileHeader.SizeOfOptionalHeader);
	if ((u_char *)(sec + nsec) > base + size)
		goto out;

#define RVA(r) process_rva(base, size, sec, nsec, (r))
	if ((imp = RVA(dir->VirtualAddress)) == NULL)
		goto out;
	for (; (u_char *)(imp + 1) <= base + size && imp->Name != 0; imp++) {
		const char	*name;

		if ((name = RVA(imp->Name)) == NULL)
			break;
		if (strcasecmp(name, "msys-2.0.dll") == 0 ||
		    strcasecmp(name, "cygwin1.dll") == 0) {
			result = 1;
			break;
		}
	}
#undef RVA

out:
	if (base != NULL)
		UnmapViewOfFile(base);
	if (map != NULL)
		CloseHandle(map);
	CloseHandle(h);
	if (!result)
		result = process_is_msys_launcher(file);
	strlcpy(last, file, sizeof last);
	last_result = result;
	return (result);
}

/*
 * Append one argument in double quotes: for a Cygwin program every
 * backslash and quote is escaped; otherwise as CommandLineToArgvW and the
 * CRTs read it.
 */
static void
process_quote(char **line, size_t *len, const char *arg, int cygwin)
{
	size_t		 need, slashes;
	const char	*cp;
	char		*out;

	need = 3 + strlen(arg) * 2;
	*line = xrealloc(*line, *len + need + 1);
	out = *line + *len;
	if (*len != 0)
		*out++ = ' ';
	*out++ = '"';
	if (cygwin) {
		for (cp = arg; *cp != '\0'; cp++) {
			if (*cp == '\\' || *cp == '"')
				*out++ = '\\';
			*out++ = *cp;
		}
		*out++ = '"';
		*out = '\0';
		*len = out - *line;
		return;
	}
	for (cp = arg; ; cp++) {
		slashes = 0;
		while (*cp == '\\') {
			slashes++;
			cp++;
		}
		if (*cp == '\0') {
			while (slashes-- > 0) {
				*out++ = '\\';
				*out++ = '\\';
			}
			break;
		}
		if (*cp == '"') {
			while (slashes-- > 0) {
				*out++ = '\\';
				*out++ = '\\';
			}
			*out++ = '\\';
			*out++ = '"';
		} else {
			while (slashes-- > 0)
				*out++ = '\\';
			*out++ = *cp;
		}
	}
	*out++ = '"';
	*out = '\0';
	*len = out - *line;
}

static int
process_is_cmd(const char *file)
{
	const char	*base;

	base = strrchr(file, '/');
	if (base == NULL || strrchr(file, '\\') > base)
		base = strrchr(file, '\\');
	base = (base == NULL) ? file : base + 1;
	return (strcasecmp(base, "cmd.exe") == 0 || strcasecmp(base, "cmd") == 0);
}

/*
 * The command line: argv[0] as given, then the arguments. cmd.exe does its
 * own parsing: "sh -c"-style argv for it becomes /d /s /c with the command
 * passed through as is.
 */
static char *
process_command_line(const char *file, char *const *argv)
{
	char	*line = NULL, *cmdline;
	size_t	 len = 0;
	int	 i, cygwin;

	cygwin = win32_is_cygwin_program(file);
	process_quote(&line, &len, argv[0], cygwin);
	if (process_is_cmd(file) && argv[1] != NULL &&
	    strcmp(argv[1], "-c") == 0 && argv[2] != NULL) {
		xasprintf(&cmdline, "%s /d /s /c \"%s\"", line, argv[2]);
		free(line);
		return (cmdline);
	}
	for (i = 1; argv[i] != NULL; i++)
		process_quote(&line, &len, argv[i], cygwin);
	return (line);
}

static int
process_file_exists(const char *path)
{
	DWORD	attributes;

	attributes = GetFileAttributesA(path);
	return (attributes != INVALID_FILE_ATTRIBUTES &&
	    (~attributes & FILE_ATTRIBUTE_DIRECTORY));
}

/*
 * The program to run, as execvp would find it: a path is used as is (with
 * .exe added if needed), a bare name is looked up in the child's PATH (or
 * this process's), trying .exe and .com as Windows does.
 */
static char *
process_resolve(const char *file, struct environ *env)
{
	struct environ_entry	*envent;
	const char		*path, *exts[] = { "", ".exe", ".com" };
	char			*copy, *dir, *next, *try, buf[PATH_MAX];
	u_int			 i;

	if (strpbrk(file, "/\\:") != NULL) {
		file = win32_path(file, buf, sizeof buf);
		for (i = 0; i < nitems(exts); i++) {
			xasprintf(&try, "%s%s", file, exts[i]);
			if (process_file_exists(try))
				return (try);
			free(try);
		}
		return (NULL);
	}

	path = NULL;
	if (env != NULL && (envent = environ_find(env, "PATH")) != NULL)
		path = envent->value;
	if (path == NULL)
		path = getenv("PATH");
	if (path == NULL)
		return (NULL);
	copy = next = xstrdup(path);
	while ((dir = strsep(&next, ";")) != NULL) {
		if (*dir == '\0')
			continue;
		for (i = 0; i < nitems(exts); i++) {
			xasprintf(&try, "%s/%s%s", dir, file, exts[i]);
			if (process_file_exists(try)) {
				free(copy);
				win32_slashes(try);
				return (try);
			}
			free(try);
		}
	}
	free(copy);
	return (NULL);
}

static int
process_env_cmp(const void *a, const void *b)
{
	return (_wcsicmp(*(wchar_t *const *)a, *(wchar_t *const *)b));
}

/*
 * A UTF-16 environment block from a tmux environment, as environ_push
 * would set it, sorted as Windows wants. Names differing only in case
 * (Path and PATH) are one variable on Windows; the first in tmux's
 * (case-sensitive) order wins.
 */
/*
 * The environment block. For an MSYS program PWD is given in MSYS form:
 * bash uses PWD as is when it names the current directory, and would show
 * the native path.
 */
static wchar_t *
process_env_block(struct environ *env, int cygwin)
{
	struct environ_entry	 *envent;
	wchar_t			**vars = NULL, *block, *bp;
	char			 *s, buf[PATH_MAX];
	const char		 *value;
	u_int			  n = 0, i, j;
	size_t			  len = 1, namelen;

	for (envent = environ_first(env); envent != NULL;
	    envent = environ_next(envent)) {
		if (envent->value == NULL || *envent->name == '\0' ||
		    (envent->flags & ENVIRON_HIDDEN))
			continue;
		value = envent->value;
		if (cygwin && strcmp(envent->name, "PWD") == 0)
			value = win32_path_msys(value, buf, sizeof buf);
		xasprintf(&s, "%s=%s", envent->name, value);
		vars = xreallocarray(vars, n + 1, sizeof *vars);
		vars[n++] = process_wide(s);
		free(s);
	}
	if (n != 0)
		qsort(vars, n, sizeof *vars, process_env_cmp);

	for (i = 0, j = 0; i < n; i++) {
		namelen = wcscspn(vars[i], L"=");
		if (j != 0 && wcscspn(vars[j - 1], L"=") == namelen &&
		    _wcsnicmp(vars[j - 1], vars[i], namelen) == 0) {
			free(vars[i]);
			continue;
		}
		vars[j++] = vars[i];
	}
	n = j;

	for (i = 0; i < n; i++)
		len += wcslen(vars[i]) + 1;
	block = bp = xcalloc(len + 1, sizeof *block);
	for (i = 0; i < n; i++) {
		wcscpy(bp, vars[i]);
		bp += wcslen(vars[i]) + 1;
		free(vars[i]);
	}
	free(vars);
	return (block);
}

/*
 * A child never gets a socket as a standard handle: MSYS programs cannot
 * read one. A socket fd becomes an anonymous pipe, with a thread here
 * copying between it and a duplicate of the socket (the caller closes its
 * own copy once the child is started, as after fork).
 */
struct process_pipe {
	HANDLE		 pipe;		/* our end */
	SOCKET		 s;
	int		 output;	/* child writes, we send */
	volatile LONG	*refs;		/* threads sharing s */
};

static DWORD WINAPI
process_pipe_thread(void *arg)
{
	struct process_pipe	*pp = arg;
	char			 buf[16384];
	DWORD			 n, written;
	int			 len, off;

	if (pp->output) {
		while (ReadFile(pp->pipe, buf, sizeof buf, &n, NULL) && n != 0) {
			for (off = 0; off < (int)n; off += len) {
				len = send(pp->s, buf + off, n - off, 0);
				if (len <= 0)
					goto out;
			}
		}
		shutdown(pp->s, SD_SEND);
	} else {
		while ((len = recv(pp->s, buf, sizeof buf, 0)) > 0) {
			for (off = 0; off < len; off += written) {
				if (!WriteFile(pp->pipe, buf + off, len - off,
				    &written, NULL))
					goto out;
			}
		}
	}
out:
	CloseHandle(pp->pipe);
	if (InterlockedDecrement(pp->refs) == 0) {
		closesocket(pp->s);
		free((void *)pp->refs);
	}
	free(pp);
	return (0);
}

/*
 * Inheritable standard handles for the child: NUL for -1, a duplicate of a
 * CRT fd's handle, or a pipe bridged to a socket. The threads start only
 * once the child exists (process_std_start).
 */
static int
process_std_handles(const int fds[3], HANDLE std[3],
    struct process_pipe *pipes[3])
{
	SECURITY_ATTRIBUTES	 sa;
	HANDLE			 h, ours, theirs;
	SOCKET			 s = INVALID_SOCKET;
	volatile LONG		*refs = NULL;
	int			 i;

	memset(&sa, 0, sizeof sa);
	sa.nLength = sizeof sa;
	sa.bInheritHandle = TRUE;
	for (i = 0; i < 3; i++) {
		std[i] = NULL;
		pipes[i] = NULL;
	}
	for (i = 0; i < 3; i++) {
		if (fds[i] == -1) {
			std[i] = CreateFileW(L"NUL", GENERIC_READ|GENERIC_WRITE,
			    FILE_SHARE_READ|FILE_SHARE_WRITE, &sa,
			    OPEN_EXISTING, 0, NULL);
			continue;
		}
		if (!win32_fd_is_socket(fds[i])) {
			h = (HANDLE)_get_osfhandle(fds[i]);
			if (h == INVALID_HANDLE_VALUE ||
			    !DuplicateHandle(GetCurrentProcess(), h,
			    GetCurrentProcess(), &std[i], 0, TRUE,
			    DUPLICATE_SAME_ACCESS))
				std[i] = INVALID_HANDLE_VALUE;
			continue;
		}
		if (i == 2 && fds[2] == fds[1] && std[1] != NULL) {
			/* stderr shares stdout's pipe. */
			DuplicateHandle(GetCurrentProcess(), std[1],
			    GetCurrentProcess(), &std[2], 0, TRUE,
			    DUPLICATE_SAME_ACCESS);
			continue;
		}
		if (s == INVALID_SOCKET || (i > 0 && fds[i] != fds[0])) {
			if (!DuplicateHandle(GetCurrentProcess(),
			    (HANDLE)(SOCKET)fds[i], GetCurrentProcess(),
			    (HANDLE *)&s, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
				std[i] = INVALID_HANDLE_VALUE;
				continue;
			}
			refs = xcalloc(1, sizeof *refs);
		}
		if (i == 0) {
			if (!CreatePipe(&theirs, &ours, &sa, 0)) {
				std[i] = INVALID_HANDLE_VALUE;
				continue;
			}
		} else {
			if (!CreatePipe(&ours, &theirs, &sa, 0)) {
				std[i] = INVALID_HANDLE_VALUE;
				continue;
			}
		}
		SetHandleInformation(ours, HANDLE_FLAG_INHERIT, 0);
		std[i] = theirs;
		pipes[i] = xcalloc(1, sizeof *pipes[i]);
		pipes[i]->pipe = ours;
		pipes[i]->s = s;
		pipes[i]->output = (i != 0);
		pipes[i]->refs = refs;
		InterlockedIncrement(refs);
	}
	for (i = 0; i < 3; i++) {
		if (std[i] == INVALID_HANDLE_VALUE)
			return (-1);
	}
	return (0);
}

/* Start the copying threads, or undo the pipes if the child failed. */
static void
process_std_start(struct process_pipe *pipes[3], int ok)
{
	HANDLE	h;
	int	i;

	for (i = 0; i < 3; i++) {
		if (pipes[i] == NULL)
			continue;
		if (ok) {
			h = CreateThread(NULL, 0, process_pipe_thread, pipes[i],
			    0, NULL);
			if (h != NULL) {
				CloseHandle(h);
				continue;
			}
		}
		CloseHandle(pipes[i]->pipe);
		if (InterlockedDecrement(pipes[i]->refs) == 0) {
			closesocket(pipes[i]->s);
			free((void *)pipes[i]->refs);
		}
		free(pipes[i]);
	}
}

/*
 * Run a stand-in in place of a program that cannot be started: on Unix the
 * child is forked first and its exec fails afterwards, so the pane, job or
 * pipe exists and its process exits with status 1 (spawn.c, job.c). The
 * stand-in is this tmux.exe, which exits at once (win32-compat.c).
 */
static pid_t
process_spawn_failed(const struct win32_spawn *sp)
{
	static char		*argv[] = { "tmux", WIN32_EXEC_FAILED, NULL };
	struct win32_spawn	 copy = *sp;
	char			 self[MAX_PATH];

	if (sp->argv == argv || GetModuleFileNameA(NULL, self,
	    sizeof self) == 0)
		return (-1);
	copy.file = self;
	copy.argv = argv;
	return (win32_spawn(&copy));
}

pid_t
win32_spawn(const struct win32_spawn *sp)
{
	STARTUPINFOEXW			 si;
	PROCESS_INFORMATION		 pi;
	SIZE_T				 size = 0;
	HANDLE				 std[3] = { NULL, NULL, NULL }, list[3];
	struct process_pipe		*pipes[3] = { NULL, NULL, NULL };
	HANDLE				 job;
	wchar_t				*wfile, *wline, *wcwd = NULL;
	wchar_t				*wenv = NULL;
	char				*file, *line, cwdbuf[PATH_MAX];
	char				 host[256];
	wchar_t				*wtitle = NULL;
	u_int				 i, nlist = 0;
	DWORD				 flags;
	struct child			*c;
	int				 saved;
	BOOL				 ok, inherit;

	if ((file = process_resolve(sp->file, sp->env)) == NULL) {
		log_debug("%s: %s: not found", __func__, sp->file);
		errno = ENOENT;
		return (process_spawn_failed(sp));
	}
	if (sp->console == NULL &&
	    process_std_handles(sp->fds, std, pipes) != 0) {
		for (i = 0; i < 3; i++) {
			if (std[i] != NULL && std[i] != INVALID_HANDLE_VALUE)
				CloseHandle(std[i]);
		}
		process_std_start(pipes, 0);
		free(file);
		errno = EBADF;
		return (-1);
	}
	for (i = 0; sp->console == NULL && i < 3; i++)
		list[nlist++] = std[i];

	job = CreateJobObjectW(NULL, NULL);

	memset(&si, 0, sizeof si);
	si.StartupInfo.cb = sizeof si;
	InitializeProcThreadAttributeList(NULL, 1, 0, &size);
	si.lpAttributeList = xmalloc(size);
	InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
	if (sp->console != NULL) {
		/*
		 * The child's console is the pseudoconsole, nothing inherited.
		 * Without STARTF_USESTDHANDLES (and NULL handles) it would
		 * get this process's standard handles, NUL in the server.
		 */
		si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
		UpdateProcThreadAttribute(si.lpAttributeList, 0,
		    PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, sp->console,
		    sizeof(HPCON), NULL, NULL);
		inherit = FALSE;
		/*
		 * ConPTY announces the console's title when it starts, by
		 * default the program's path; a pane's default title is the
		 * host name (window.c), so start with that instead.
		 */
		if (gethostname(host, sizeof host) == 0) {
			wtitle = process_wide(host);
			si.StartupInfo.lpTitle = wtitle;
		}
		flags = 0;
	} else {
		si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
		si.StartupInfo.hStdInput = std[0];
		si.StartupInfo.hStdOutput = std[1];
		si.StartupInfo.hStdError = std[2];
		UpdateProcThreadAttribute(si.lpAttributeList, 0,
		    PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list,
		    nlist * sizeof *list, NULL, NULL);
		inherit = TRUE;
		/*
		 * Without a console of our own (the server), a console child
		 * would open a window; with one (a client), it shares ours.
		 */
		flags = (GetConsoleCP() == 0) ? CREATE_NO_WINDOW : 0;
	}

	line = process_command_line(file, sp->argv);
	wline = process_wide(line);
	wfile = process_wide(file);
	if (sp->cwd != NULL)
		wcwd = process_wide(win32_path(sp->cwd, cwdbuf, sizeof cwdbuf));
	if (sp->env != NULL)
		wenv = process_env_block(sp->env,
		    win32_is_cygwin_program(file));

	flags |= CREATE_UNICODE_ENVIRONMENT|EXTENDED_STARTUPINFO_PRESENT;
	/*
	 * Started suspended and put in its job before it runs, so nothing it
	 * starts escapes the job. Not PROC_THREAD_ATTRIBUTE_JOB_LIST: with it
	 * CreateProcess fails with access denied for a packaged (Store) app.
	 */
	if (job != NULL)
		flags |= CREATE_SUSPENDED;
	ok = CreateProcessW(wfile, wline, NULL, NULL, inherit, flags, wenv,
	    wcwd, &si.StartupInfo, &pi);
	saved = ok ? 0 : win32_errno_from_win(GetLastError());

	log_debug("%s: %s: %s: %s", __func__, file, line,
	    ok ? "ok" : strerror(saved));
	DeleteProcThreadAttributeList(si.lpAttributeList);
	free(si.lpAttributeList);
	free(file);
	free(line);
	free(wline);
	free(wfile);
	free(wcwd);
	free(wenv);
	free(wtitle);
	for (i = 0; i < 3; i++) {
		if (std[i] != NULL)
			CloseHandle(std[i]);
	}
	process_std_start(pipes, ok);
	if (!ok) {
		if (job != NULL)
			CloseHandle(job);
		errno = saved;
		return (process_spawn_failed(sp));
	}
	if (job != NULL) {
		if (!AssignProcessToJobObject(job, pi.hProcess)) {
			log_debug("%s: no job: %lu", __func__, GetLastError());
			CloseHandle(job);
			job = NULL;
		}
		ResumeThread(pi.hThread);
	}
	CloseHandle(pi.hThread);

	if (sp->job != NULL) {
		*sp->job = NULL;
		if (job != NULL)
			DuplicateHandle(GetCurrentProcess(), job,
			    GetCurrentProcess(), (HANDLE *)sp->job, 0, FALSE,
			    DUPLICATE_SAME_ACCESS);
	}
	c = xcalloc(1, sizeof *c);
	c->pid = pi.dwProcessId;
	c->process = pi.hProcess;
	c->job = job;
	c->on_exit = sp->exited;
	c->on_exit_arg = sp->exited_arg;
	AcquireSRWLockExclusive(&child_lock);
	c->next = children;
	children = c;
	ReleaseSRWLockExclusive(&child_lock);
	RegisterWaitForSingleObject(&c->wait, c->process, process_exited, c,
	    INFINITE, WT_EXECUTEONLYONCE);
	return (c->pid);
}

/*
 * What job_run's child branch does before exec: cwd with the same
 * fallbacks, PWD, SHELL for default-shell commands, and the argv: the
 * command under shell -c, or the arguments run directly. *argvp is a copy
 * to free with cmd_free_argv, or NULL.
 */
static void
process_job(struct win32_spawn *sp, const char *cmd, int argc, char **argv,
    struct environ *env, const char *cwd, const char *shell,
    const char *argv0, int flags, const char *shellargv[4], char ***argvp)
{
	const char	*home;
	struct stat	 sb;

	*argvp = NULL;
	if (cwd != NULL) {
		if (stat(cwd, &sb) == 0 && S_ISDIR(sb.st_mode))
			sp->cwd = cwd;
		else if ((home = find_home()) != NULL)
			sp->cwd = home;
		else
			sp->cwd = "/";
		environ_set(env, "PWD", 0, "%s", sp->cwd);
	}
	sp->env = env;
	if (cmd != NULL) {
		if (flags & JOB_DEFAULTSHELL)
			environ_set(env, "SHELL", 0, "%s", shell);
		shellargv[0] = argv0;
		shellargv[1] = "-c";
		shellargv[2] = cmd;
		shellargv[3] = NULL;
		sp->file = shell;
		sp->argv = (char *const *)shellargv;
	} else {
		*argvp = cmd_copy_argv(argc, argv);
		sp->file = (*argvp)[0];
		sp->argv = *argvp;
	}
}

/* job_run without a pty: stdin and stdout on the job socket. */
pid_t
win32_spawn_job(const char *cmd, int argc, char **argv, struct environ *env,
    const char *cwd, const char *shell, const char *argv0, int fd, int flags)
{
	struct win32_spawn	 sp;
	const char		*shellargv[4];
	char			**argvp;
	pid_t			 pid;

	memset(&sp, 0, sizeof sp);
	process_job(&sp, cmd, argc, argv, env, cwd, shell, argv0, flags,
	    shellargv, &argvp);
	sp.fds[0] = fd;
	sp.fds[1] = fd;
	sp.fds[2] = (flags & JOB_SHOWSTDERR) ? fd : -1;
	pid = win32_spawn(&sp);
	if (argvp != NULL)
		cmd_free_argv(argc, argvp);
	return (pid);
}

/* job_run with a pty (JOB_PTY, popups): on a pseudoconsole. */
pid_t
win32_spawn_job_pty(const char *cmd, int argc, char **argv,
    struct environ *env, const char *cwd, const char *shell,
    const char *argv0, const struct winsize *ws, int *master, char *tty)
{
	struct win32_spawn	 sp;
	struct pty		*pty;
	const char		*shellargv[4];
	char			**argvp;
	pid_t			 pid;

	memset(&sp, 0, sizeof sp);
	if ((pty = win32_pty_prepare(ws, &sp, env)) == NULL)
		return (-1);
	process_job(&sp, cmd, argc, argv, env, cwd, shell, argv0, JOB_PTY,
	    shellargv, &argvp);
	pid = win32_spawn(&sp);
	if (argvp != NULL)
		cmd_free_argv(argc, argvp);
	*master = win32_pty_started(pty, pid, tty, TTY_NAME_MAX);
	return (pid);
}

/*
 * The fork-and-exec in pipe-pane: the server's environment, stdin and/or
 * stdout on the pipe socket, the rest NUL.
 */
pid_t
win32_spawn_pipe(const char *cmd, int fd, int in, int out)
{
	struct win32_spawn	 sp;
	const char		*argv[4];

	memset(&sp, 0, sizeof sp);
	sp.fds[0] = out ? fd : -1;
	sp.fds[1] = in ? fd : -1;
	sp.fds[2] = -1;
	argv[0] = "sh";
	argv[1] = "-c";
	argv[2] = cmd;
	argv[3] = NULL;
	sp.file = _PATH_BSHELL;
	sp.argv = (char *const *)argv;
	return (win32_spawn(&sp));
}

char	win32_bshell[MAX_PATH];

/* Find the system shell (_PATH_BSHELL). */
static void
process_bshell_init(void)
{
	const char	*root, *comspec;

	if ((root = win32_git_root()) != NULL) {
		snprintf(win32_bshell, MAX_PATH, "%s/bin/sh.exe", root);
		if (GetFileAttributesA(win32_bshell) != INVALID_FILE_ATTRIBUTES)
			return;
	}
	if ((comspec = getenv("COMSPEC")) != NULL)
		strlcpy(win32_bshell, comspec, MAX_PATH);
	else
		strlcpy(win32_bshell, "C:/Windows/System32/cmd.exe", MAX_PATH);
	win32_slashes(win32_bshell);
}

/*
 * An MSYS-style $SHELL (/usr/bin/bash, as Git Bash sets it) is rewritten to
 * the Windows path of the same program under Git for Windows, so getshell
 * and default-shell see an absolute path they can run.
 */
static void
process_shell_init(void)
{
	const char	*shell, *root;
	char		 path[MAX_PATH];

	process_bshell_init();

	shell = getenv("SHELL");
	if (shell != NULL && win32_path_absolute(shell)) {
		strlcpy(path, shell, sizeof path);
		win32_slashes(path);
		setenv("SHELL", path, 1);
		return;
	}
	if (shell == NULL || *shell != '/' || shell[1] == '/')
		return;
	if ((root = win32_git_root()) == NULL)
		return;
	snprintf(path, sizeof path, "%s%s.exe", root, shell);
	if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
		snprintf(path, sizeof path, "%s%s", root, shell);
		if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES)
			return;
	}
	setenv("SHELL", path, 1);
}
#pragma section(".CRT$XCU", read)
__declspec(allocate(".CRT$XCU")) __attribute__((used))
static void (*process_shell_init_p)(void) = process_shell_init;

/*
 * system(3) runs the command with the system shell, as POSIX says, rather
 * than the CRT's cmd.exe; the client uses it for lock-command.
 */
int
system(const char *command)
{
	struct win32_spawn	 sp;
	const char		*argv[4];
	pid_t			 pid;
	int			 status;

	if (command == NULL)
		return (1);
	memset(&sp, 0, sizeof sp);
	argv[0] = "sh";
	argv[1] = "-c";
	argv[2] = command;
	argv[3] = NULL;
	sp.file = _PATH_BSHELL;
	sp.argv = (char *const *)argv;
	sp.fds[0] = STDIN_FILENO;
	sp.fds[1] = STDOUT_FILENO;
	sp.fds[2] = STDERR_FILENO;
	if ((pid = win32_spawn(&sp)) == -1)
		return (-1);
	if (waitpid(pid, &status, 0) == -1)
		return (-1);
	return (status);
}
