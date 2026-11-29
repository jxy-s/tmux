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
 * Panes on ConPTY. A pane's fd (the pty master on Unix) is one end of a
 * socketpair; a reader thread copies the pseudoconsole's output into the
 * other end and a writer thread copies input from it to the pseudoconsole.
 * TIOCSWINSZ resizes the pseudoconsole. ConPTY keeps its output open after
 * the program exits, so the pseudoconsole is closed when the pane's process
 * exits, which ends the output as a pty does. ClosePseudoConsole waits for
 * output to drain, so it always runs on a separate thread with the reader
 * still draining.
 */

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "tmux.h"
#include "win32.h"

struct pty {
	int		 fd;		/* tmux's end */
	int		 thread_end;
	HPCON		 console;
	HANDLE		 input;		/* we write */
	HANDLE		 output;	/* we read */
	HANDLE		 reader;
	HANDLE		 writer;
	HANDLE		 job;
	pid_t		 pid;
	char		 name[32];
	volatile LONG	 closed;	/* pseudoconsole closed */
	volatile LONG	 detached;	/* tmux closed its fd */
	struct pty	*next;
};

static struct pty	*ptys;
static SRWLOCK		 pty_lock = SRWLOCK_INIT;
static volatile LONG	 pty_next_id;

static HRESULT	(WINAPI *pty_create)(COORD, HANDLE, HANDLE, DWORD, HPCON *);
static HRESULT	(WINAPI *pty_resize)(HPCON, COORD);
static void	(WINAPI *pty_close)(HPCON);

/*
 * conpty.dll (with OpenConsole.exe) beside tmux.exe is newer than the
 * system's ConPTY and preferred when present; otherwise kernel32's.
 */
static void
pty_load(void)
{
	static int	 done;
	wchar_t		 path[MAX_PATH], *cp;
	HMODULE		 mod = NULL;

	if (done)
		return;
	done = 1;
	if (GetModuleFileNameW(NULL, path, MAX_PATH) != 0 &&
	    (cp = wcsrchr(path, L'\\')) != NULL) {
		wcscpy(cp + 1, L"conpty.dll");
		mod = LoadLibraryExW(path, NULL,
		    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|
		    LOAD_LIBRARY_SEARCH_SYSTEM32);
	}
	if (mod != NULL) {
		pty_create = (void *)GetProcAddress(mod,
		    "ConptyCreatePseudoConsole");
		pty_resize = (void *)GetProcAddress(mod,
		    "ConptyResizePseudoConsole");
		pty_close = (void *)GetProcAddress(mod,
		    "ConptyClosePseudoConsole");
		if (pty_create != NULL && pty_resize != NULL &&
		    pty_close != NULL) {
			log_debug("%s: using conpty.dll", __func__);
			return;
		}
	}
	pty_create = CreatePseudoConsole;
	pty_resize = ResizePseudoConsole;
	pty_close = ClosePseudoConsole;
}

static COORD
pty_size(const struct winsize *ws)
{
	COORD	size;

	size.X = ws->ws_col == 0 ? 80 : ws->ws_col;
	size.Y = ws->ws_row == 0 ? 24 : ws->ws_row;
	return (size);
}

/*
 * Remove the title ConPTY announces when it starts (the host name, set by
 * win32_spawn_pane), which is already the pane's default title: passed on,
 * it would replace a title given with -T and fire pane-title-changed. It
 * is looked for only once, in the first bytes of output.
 */
static DWORD
pty_strip_title(char *buf, DWORD n, const char *title)
{
	char	*cp, *end;
	size_t	 len;

	len = strlen(title);
	for (cp = buf; cp + 5 + len <= buf + n; cp++) {
		if (memcmp(cp, "\033]0;", 4) != 0)
			continue;
		end = cp + 4;
		if (memcmp(end, title, len) != 0 || end[len] != '\007')
			continue;
		end += len + 1;
		memmove(cp, end, buf + n - end);
		return (n - (DWORD)(end - cp));
	}
	return (n);
}

static DWORD WINAPI
pty_reader(void *arg)
{
	struct pty	*pty = arg;
	char		 buf[16384], title[256];
	DWORD		 n, seen = 0;
	int		 off, sent;

	if (gethostname(title, sizeof title) != 0)
		seen = 256;
	while (ReadFile(pty->output, buf, sizeof buf, &n, NULL) && n != 0) {
		/* Once tmux has let go, keep draining so ConPTY can close. */
		if (pty->detached)
			continue;
		if (seen < 256) {
			off = n;
			n = pty_strip_title(buf, n, title);
			seen = (n != (DWORD)off) ? 256 : seen + n;
		}
		for (off = 0; off < (int)n; off += sent) {
			sent = send((SOCKET)pty->thread_end, buf + off,
			    n - off, 0);
			if (sent <= 0)
				break;
		}
	}
	/*
	 * The output ended with the pseudoconsole still open: its host died
	 * under the pane. Hang up, as a Unix tty does when it goes away; an
	 * MSYS program left on a dead console never exits, and it would
	 * outlive the server.
	 */
	if (!pty->closed && !pty->detached && pty->pid > 0 &&
	    win32_child_running(pty->pid)) {
		log_debug("%s: %ld: console host gone", __func__,
		    (long)pty->pid);
		killpg(pty->pid, SIGHUP);
	}
	shutdown((SOCKET)pty->thread_end, SD_SEND);
	return (0);
}

static DWORD WINAPI
pty_writer(void *arg)
{
	struct pty	*pty = arg;
	char		 buf[4096];
	DWORD		 written;
	int		 n, off;

	for (;;) {
		n = recv((SOCKET)pty->thread_end, buf, sizeof buf, 0);
		if (n <= 0)
			break;
		for (off = 0; off < n; off += written) {
			if (!WriteFile(pty->input, buf + off, n - off, &written,
			    NULL))
				return (0);
		}
	}
	return (0);
}

static DWORD WINAPI
pty_close_thread(void *arg)
{
	struct pty	*pty = arg;

	if (InterlockedExchange(&pty->closed, 1) == 0) {
		/* Ends the attached programs and, once drained, the output. */
		pty_close(pty->console);
		CloseHandle(pty->input);
		pty->input = INVALID_HANDLE_VALUE;
	}
	return (0);
}

/* The pane's process exited: close the pseudoconsole so output ends. */
static void
pty_exited(void *arg)
{
	struct pty	*pty = arg;
	HANDLE		 h;

	h = CreateThread(NULL, 0, pty_close_thread, pty, 0, NULL);
	if (h != NULL)
		CloseHandle(h);
}

static struct pty *
pty_find(int fd)
{
	struct pty	*pty;

	AcquireSRWLockShared(&pty_lock);
	for (pty = ptys; pty != NULL; pty = pty->next) {
		if (pty->fd == fd)
			break;
	}
	ReleaseSRWLockShared(&pty_lock);
	return (pty);
}

int
win32_pty_is(int fd)
{
	return (fd >= 0 && pty_find(fd) != NULL);
}

int
win32_pty_resize(int fd, const struct winsize *ws)
{
	struct pty	*pty;

	if ((pty = pty_find(fd)) == NULL) {
		errno = ENOTTY;
		return (-1);
	}
	if (pty->closed)
		return (0);
	if (FAILED(pty_resize(pty->console, pty_size(ws)))) {
		errno = EINVAL;
		return (-1);
	}
	return (0);
}

/*
 * tmux closed the pane fd. Unlink the pty and tear it down off this
 * thread: closing the pseudoconsole blocks until output has drained.
 */
static DWORD WINAPI
pty_free_thread(void *arg)
{
	struct pty	*pty = arg;

	pty_close_thread(pty);
	WaitForSingleObject(pty->reader, INFINITE);
	WaitForSingleObject(pty->writer, INFINITE);
	CloseHandle(pty->reader);
	CloseHandle(pty->writer);
	CloseHandle(pty->output);
	if (pty->job != NULL)
		CloseHandle(pty->job);
	close(pty->thread_end);
	/* The exit callback may still hold the pointer; it is not freed. */
	return (0);
}

void
win32_pty_close(int fd)
{
	struct pty	*pty, **pp;
	HANDLE		 h;

	AcquireSRWLockExclusive(&pty_lock);
	for (pp = &ptys; (pty = *pp) != NULL; pp = &pty->next) {
		if (pty->fd == fd)
			break;
	}
	if (pty != NULL)
		*pp = pty->next;
	ReleaseSRWLockExclusive(&pty_lock);
	if (pty == NULL)
		return;

	pty->detached = 1;
	/* The writer sees EOF; the reader's sends now fail or are skipped. */
	shutdown((SOCKET)pty->fd, SD_BOTH);
	h = CreateThread(NULL, 0, pty_free_thread, pty, 0, NULL);
	if (h != NULL)
		CloseHandle(h);
}

/* The job object holding the pane's processes, for osdep-win32.c. */
HANDLE
win32_pty_job(int fd)
{
	struct pty	*pty;

	if ((pty = pty_find(fd)) == NULL)
		return (NULL);
	return (pty->job);
}

static struct pty *
pty_open(const struct winsize *ws)
{
	struct pty	*pty;
	HANDLE		 in_read, out_write;
	int		 pair[2];
	HRESULT		 hr;

	pty_load();
	pty = xcalloc(1, sizeof *pty);
	if (!CreatePipe(&in_read, &pty->input, NULL, 0)) {
		free(pty);
		win32_set_errno_win();
		return (NULL);
	}
	if (!CreatePipe(&pty->output, &out_write, NULL, 0)) {
		CloseHandle(in_read);
		CloseHandle(pty->input);
		free(pty);
		win32_set_errno_win();
		return (NULL);
	}
	hr = pty_create(pty_size(ws), in_read, out_write, 0, &pty->console);
	CloseHandle(in_read);
	CloseHandle(out_write);
	if (FAILED(hr)) {
		CloseHandle(pty->input);
		CloseHandle(pty->output);
		free(pty);
		errno = EIO;
		return (NULL);
	}
	if (win32_socketpair(pair) != 0) {
		pty_close(pty->console);
		CloseHandle(pty->input);
		CloseHandle(pty->output);
		free(pty);
		return (NULL);
	}
	pty->fd = pair[0];
	pty->thread_end = pair[1];
	return (pty);
}

static void
pty_start(struct pty *pty)
{
	pty->reader = CreateThread(NULL, 0, pty_reader, pty, 0, NULL);
	pty->writer = CreateThread(NULL, 0, pty_writer, pty, 0, NULL);
	AcquireSRWLockExclusive(&pty_lock);
	pty->next = ptys;
	ptys = pty;
	ReleaseSRWLockExclusive(&pty_lock);
}

static void
pty_discard(struct pty *pty)
{
	pty_close(pty->console);
	CloseHandle(pty->input);
	CloseHandle(pty->output);
	close(pty->fd);
	close(pty->thread_end);
	free(pty);
}

/*
 * Make a pseudoconsole for a child about to be spawned and point the spawn
 * at it. After win32_spawn, win32_pty_started finishes (or undoes) it.
 * The tty's name goes into the child's environment, where ttyname() finds
 * it, so a client in the pane names itself as the pane's tty, as on Unix.
 */
struct pty *
win32_pty_prepare(const struct winsize *ws, struct win32_spawn *sp,
    struct environ *env)
{
	struct pty	*pty;

	if ((pty = pty_open(ws)) == NULL)
		return (NULL);
	/* Unique across servers, as a pty's name is across the system. */
	snprintf(pty->name, sizeof pty->name, "/dev/conpty%lu.%ld",
	    GetCurrentProcessId(), InterlockedIncrement(&pty_next_id));
	environ_set(env, WIN32_TTY_ENV, 0, "%s", pty->name);
	sp->console = pty->console;
	sp->job = (void **)&pty->job;
	sp->exited = pty_exited;
	sp->exited_arg = pty;
	return (pty);
}

/* Returns the master fd, naming the tty, or -1 if the spawn failed. */
int
win32_pty_started(struct pty *pty, pid_t pid, char *tty, size_t ttysize)
{
	if (pid == -1) {
		pty_discard(pty);
		return (-1);
	}
	pty->pid = pid;
	strlcpy(tty, pty->name, ttysize);
	pty_start(pty);
	return (pty->fd);
}

/*
 * The fork-and-exec in spawn_pane: run the pane's command on a new
 * pseudoconsole. The process has already changed to the pane's directory
 * (spawn.c does that around fdforkpty), so the child inherits it; PWD is
 * set as the child branch would. argv follows the child branch: several
 * arguments run directly, one goes to the shell's -c, none starts a login
 * shell ("-name" as argv[0]).
 */
pid_t
win32_spawn_pane(struct window_pane *wp, struct environ *env,
    const char *cwd, const struct winsize *ws)
{
	struct win32_spawn	  sp;
	struct pty		 *pty;
	const char		 *cp, *shellargv[4];
	char			**argvp = NULL, *argv0 = NULL;
	pid_t			  pid;

	memset(&sp, 0, sizeof sp);
	if ((pty = win32_pty_prepare(ws, &sp, env)) == NULL)
		return (-1);
	if (cwd != NULL)
		environ_set(env, "PWD", 0, "%s", cwd);
	/*
	 * MSYS2 and Git for Windows login shells change to $HOME in
	 * /etc/profile unless this is set; panes start in their directory.
	 */
	if (environ_find(env, "CHERE_INVOKING") == NULL)
		environ_set(env, "CHERE_INVOKING", 0, "1");
	sp.env = env;

	cp = strrchr(wp->shell, '/');
	if (cp == NULL || cp[1] == '\0')
		cp = wp->shell;
	else
		cp++;
	if (wp->argc > 1) {
		argvp = cmd_copy_argv(wp->argc, wp->argv);
		sp.file = argvp[0];
		sp.argv = argvp;
	} else if (wp->argc == 1) {
		shellargv[0] = cp;
		shellargv[1] = "-c";
		shellargv[2] = wp->argv[0];
		shellargv[3] = NULL;
		sp.file = wp->shell;
		sp.argv = (char *const *)shellargv;
	} else {
		xasprintf(&argv0, "-%s", cp);
		shellargv[0] = argv0;
		shellargv[1] = NULL;
		sp.file = wp->shell;
		sp.argv = (char *const *)shellargv;
	}
	pid = win32_spawn(&sp);
	if (argvp != NULL)
		cmd_free_argv(wp->argc, argvp);
	free(argv0);
	wp->fd = win32_pty_started(pty, pid, wp->tty, sizeof wp->tty);
	return (pid);
}
