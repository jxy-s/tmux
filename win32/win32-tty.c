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
 * Terminals. A console belongs to the processes attached to it, so the
 * server cannot use a client's console the way it uses a client's tty on
 * Unix. When a client passes its console fd (win32-fdpass.c), it passes a
 * socket instead and proxies between that socket and its console: bytes
 * from the server go to the console's output, keystrokes (as VT sequences,
 * the byte stream a Unix tty gives) go back.
 *
 * The termios and window size the server would read and set on the tty
 * live in a small shared section next to the socket. The server's
 * tcsetattr there (raw when tty_start_tty runs, restored when
 * tty_stop_tty does) switches the console between VT input, read by the
 * proxy, and its own line mode, left alone; a console resize updates the
 * size and raises SIGWINCH in the client, which then tells the server as
 * on Unix.
 *
 * The same termios mapping serves tcgetattr/tcsetattr on a console in this
 * process, and the console's size answers TIOCGWINSZ.
 */

#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include <ntsecapi.h>

#include "tmux.h"
#include "win32.h"

struct tty_shared {
	struct winsize	 ws;
	struct termios	 tio;
	volatile LONG	 seq;
	volatile LONG	 lines;		/* the server reads, raw or not */
};

/* A console passed to the server, seen from this (the client) side. */
struct tty_proxy {
	HANDLE			 in;		/* console input */
	HANDLE			 out;		/* CONOUT$ */
	int			 thread_end;
	int			 peer;		/* the end the server gets */
	HANDLE			 section;
	struct tty_shared	*shared;
	HANDLE			 event;		/* server changed tio */
	HANDLE			 reader;
	HANDLE			 writer;

	volatile LONG		 xda_pending;	/* server asked XTVERSION */
	char			 held[64];	/* DA1 reply held back */
	size_t			 heldlen;
	ULONGLONG		 held_at;
	int			 held_ready;	/* what it waited for came */
	int			 sequence;	/* where the input sent ends */

	struct tty_proxy	*next;
};

/* A terminal socket received from a client (the server side). */
struct tty_remote {
	int			 fd;
	char			 name[32];
	HANDLE			 section;
	struct tty_shared	*shared;
	HANDLE			 event;
	struct tty_remote	*next;
};

static struct tty_proxy		*tty_proxies;
static struct tty_proxy		*tty_stdin;	/* the one with a reader */
static struct tty_remote	*tty_remotes;
static SRWLOCK			 tty_lock = SRWLOCK_INIT;

/* The console's original modes, restored at exit. */
static int			 tty_saved;
static DWORD			 tty_saved_in, tty_saved_out;
static UINT			 tty_saved_cp, tty_saved_outcp;
static HANDLE			 tty_saved_in_h, tty_saved_out_h;

/* This process, not the server or a parent, made its console raw. */
static int			 tty_self_raw;

static HANDLE
tty_handle(int fd)
{
	if (fd < 0 || win32_fd_is_socket(fd))
		return (INVALID_HANDLE_VALUE);
	return ((HANDLE)_get_osfhandle(fd));
}

static int
tty_is_console(HANDLE h)
{
	DWORD	mode;

	return (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode));
}

static int
tty_is_input(HANDLE h)
{
	DWORD	n;

	return (GetNumberOfConsoleInputEvents(h, &n) != 0);
}

static struct tty_remote *
tty_remote(int fd)
{
	struct tty_remote	*tr;

	AcquireSRWLockShared(&tty_lock);
	for (tr = tty_remotes; tr != NULL; tr = tr->next) {
		if (tr->fd == fd)
			break;
	}
	ReleaseSRWLockShared(&tty_lock);
	return (tr);
}

static void
tty_restore(void)
{
	if (!tty_saved)
		return;
	SetConsoleMode(tty_saved_in_h, tty_saved_in);
	SetConsoleMode(tty_saved_out_h, tty_saved_out);
	SetConsoleCP(tty_saved_cp);
	SetConsoleOutputCP(tty_saved_outcp);
}

/* Remember the console's modes before changing them, once. */
static void
tty_save(void)
{
	if (tty_saved)
		return;
	tty_saved_in_h = CreateFileW(L"CONIN$", GENERIC_READ|GENERIC_WRITE,
	    FILE_SHARE_READ|FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	tty_saved_out_h = CreateFileW(L"CONOUT$", GENERIC_READ|GENERIC_WRITE,
	    FILE_SHARE_READ|FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (tty_saved_in_h == INVALID_HANDLE_VALUE ||
	    tty_saved_out_h == INVALID_HANDLE_VALUE)
		return;
	GetConsoleMode(tty_saved_in_h, &tty_saved_in);
	GetConsoleMode(tty_saved_out_h, &tty_saved_out);
	tty_saved_cp = GetConsoleCP();
	tty_saved_outcp = GetConsoleOutputCP();
	tty_saved = 1;
	atexit(tty_restore);
}

/*
 * Set the console from termios. Without ICANON: VT input, raw (^C arrives
 * as a byte). Without OPOST: no carriage return added to a line feed.
 * Output always interprets VT sequences in UTF-8 and wraps at the margin.
 */
static void
tty_apply(const struct termios *tio)
{
	DWORD	in, out;

	tty_save();
	if (!tty_saved)
		return;
	if (tio->c_lflag & ICANON) {
		in = tty_saved_in;
		if (tio->c_lflag & ECHO)
			in |= ENABLE_ECHO_INPUT|ENABLE_LINE_INPUT;
		if (tio->c_lflag & ISIG)
			in |= ENABLE_PROCESSED_INPUT;
		in &= ~ENABLE_VIRTUAL_TERMINAL_INPUT;
	} else {
		in = ENABLE_VIRTUAL_TERMINAL_INPUT|ENABLE_WINDOW_INPUT|
		    ENABLE_EXTENDED_FLAGS;
		if (tio->c_lflag & ISIG)
			in |= ENABLE_PROCESSED_INPUT;
	}
	out = ENABLE_PROCESSED_OUTPUT|ENABLE_WRAP_AT_EOL_OUTPUT|
	    ENABLE_VIRTUAL_TERMINAL_PROCESSING;
	if (~tio->c_oflag & OPOST)
		out |= DISABLE_NEWLINE_AUTO_RETURN;
	SetConsoleMode(tty_saved_in_h, in);
	SetConsoleMode(tty_saved_out_h, out);
	SetConsoleCP(CP_UTF8);
	SetConsoleOutputCP(CP_UTF8);
}

/* termios for the console as it is now. */
static void
tty_current(struct termios *tio)
{
	DWORD	in = 0, out = 0;

	memset(tio, 0, sizeof *tio);
	tio->c_iflag = ICRNL|IXON|IUTF8;
	tio->c_oflag = OPOST|ONLCR;
	tio->c_cflag = CS8|CREAD;
	tio->c_lflag = ISIG|ICANON|ECHO|ECHOE|ECHOK|IEXTEN;
	tio->c_cc[VINTR] = 0x03;
	tio->c_cc[VQUIT] = 0x1c;
	tio->c_cc[VERASE] = 0x7f;
	tio->c_cc[VKILL] = 0x15;
	tio->c_cc[VEOF] = 0x04;
	tio->c_cc[VSTART] = 0x11;
	tio->c_cc[VSTOP] = 0x13;
	tio->c_cc[VSUSP] = 0x1a;
	tio->c_cc[VMIN] = 1;
	tio->c_ispeed = tio->c_ospeed = B38400;

	tty_save();
	if (!tty_saved)
		return;
	GetConsoleMode(tty_saved_in_h, &in);
	GetConsoleMode(tty_saved_out_h, &out);
	if (~in & ENABLE_LINE_INPUT)
		tio->c_lflag &= ~ICANON;
	if (~in & ENABLE_ECHO_INPUT)
		tio->c_lflag &= ~(ECHO|ECHOE|ECHOK);
	if (~in & ENABLE_PROCESSED_INPUT)
		tio->c_lflag &= ~ISIG;
	if (out & DISABLE_NEWLINE_AUTO_RETURN)
		tio->c_oflag &= ~(OPOST|ONLCR);
}

static int
tty_size(HANDLE out, struct winsize *ws)
{
	CONSOLE_SCREEN_BUFFER_INFO	info;

	if (!GetConsoleScreenBufferInfo(out, &info))
		return (-1);
	memset(ws, 0, sizeof *ws);
	ws->ws_col = info.srWindow.Right - info.srWindow.Left + 1;
	ws->ws_row = info.srWindow.Bottom - info.srWindow.Top + 1;
	return (0);
}

static DWORD WINAPI
tty_writer(void *arg)
{
	struct tty_proxy	*tp = arg;
	char			 buf[16384];
	DWORD			 written;
	int			 n, off;

	for (;;) {
		n = recv((SOCKET)tp->thread_end, buf, sizeof buf, 0);
		if (n <= 0)
			break;
		if (memmem(buf, n, "\033[>q", 4) != NULL)
			InterlockedExchange(&tp->xda_pending, 1);
		for (off = 0; off < n; off += written) {
			if (!WriteFile(tp->out, buf + off, n - off, &written,
			    NULL))
				return (0);
		}
	}
	return (0);
}

#define TTY_HOLD_MS	200

#define TTY_SEQ_NONE	0
#define TTY_SEQ_ESC	1
#define TTY_SEQ_CSI	2
#define TTY_SEQ_STRING	3

/* Length of a complete reply of the given kind at buf, or 0. */
static size_t
tty_reply(const char *buf, size_t len, int xda)
{
	size_t	i;

	if (xda) {
		if (len < 4 || memcmp(buf, "\033P>|", 4) != 0)
			return (0);
		for (i = 4; i + 1 < len; i++) {
			if (buf[i] == '\033' && buf[i + 1] == '\\')
				return (i + 2);
		}
		return (0);
	}
	if (len < 3 || memcmp(buf, "\033[?", 3) != 0)
		return (0);
	for (i = 3; i < len; i++) {
		if (buf[i] == 'c')
			return (i + 1);
		if (buf[i] != ';' && (buf[i] < '0' || buf[i] > '9'))
			return (0);
	}
	return (0);
}

static void
tty_flush_held(struct tty_proxy *tp)
{
	if (tp->heldlen != 0)
		send((SOCKET)tp->thread_end, tp->held, (int)tp->heldlen, 0);
	tp->heldlen = 0;
	tp->held_ready = 0;
	InterlockedExchange(&tp->xda_pending, 0);
}

/*
 * Follow escape sequences in the input sent, which a read may split: the
 * result is TTY_SEQ_NONE if it ends outside one.
 */
static void
tty_follow(struct tty_proxy *tp, const char *buf, size_t len)
{
	size_t	i;

	for (i = 0; i < len; i++) {
		if (buf[i] == '\033') {
			tp->sequence = TTY_SEQ_ESC;
			continue;
		}
		switch (tp->sequence) {
		case TTY_SEQ_ESC:
			if (buf[i] == '[')
				tp->sequence = TTY_SEQ_CSI;
			else if (buf[i] != '\0' &&
			    strchr("P]_^X", buf[i]) != NULL)
				tp->sequence = TTY_SEQ_STRING;
			else
				tp->sequence = TTY_SEQ_NONE;
			break;
		case TTY_SEQ_CSI:
			if (buf[i] >= 0x40 && buf[i] <= 0x7e)
				tp->sequence = TTY_SEQ_NONE;
			break;
		case TTY_SEQ_STRING:
			if (buf[i] == '\007')
				tp->sequence = TTY_SEQ_NONE;
			break;
		}
	}
}

/*
 * Send input to the server. The server asks DA2, XTVERSION and DA1 in that
 * order and takes the DA1 reply as the last. A console (conhost, or ConPTY
 * under Windows Terminal) answers DA1 itself but passes XTVERSION on to the
 * terminal behind it, whose reply comes later and would be read as keys. So
 * while an XTVERSION reply is due, a DA1 reply is held back until it comes,
 * or for TTY_HOLD_MS, and then sent where no other sequence is split.
 */
static void
tty_send(struct tty_proxy *tp, char *buf, size_t len)
{
	size_t	i, n;
	int	xda = 0;

	if (tp->xda_pending) {
		for (i = 0; i < len; i++) {
			if (buf[i] != '\033')
				continue;
			if (tty_reply(buf + i, len - i, 1) != 0)
				xda = 1;
			if (xda || tp->heldlen != 0 ||
			    (n = tty_reply(buf + i, len - i, 0)) == 0 ||
			    n > sizeof tp->held)
				continue;
			memcpy(tp->held, buf + i, n);
			tp->heldlen = n;
			tp->held_at = GetTickCount64();
			memmove(buf + i, buf + i + n, len - i - n);
			len -= n;
			i--;
		}
	}
	if (len != 0)
		send((SOCKET)tp->thread_end, buf, (int)len, 0);
	tty_follow(tp, buf, len);
	if (xda)
		tp->held_ready = 1;
	if (tp->held_ready &&
	    (tp->heldlen == 0 || tp->sequence == TTY_SEQ_NONE))
		tty_flush_held(tp);
}

/* Send keystrokes, as UTF-8; a resize updates the size and signals. */
static void
tty_input(struct tty_proxy *tp)
{
	INPUT_RECORD	 records[64];
	KEY_EVENT_RECORD *key;
	DWORD		 n, i, j;
	char		 buf[64 * 4 * 4];
	size_t		 len = 0;
	wchar_t		 wc[2];
	int		 nw, k;
	static wchar_t	 high;
	struct winsize	 ws;

	if (!ReadConsoleInputW(tp->in, records, nitems(records), &n))
		return;
	for (i = 0; i < n; i++) {
		if (records[i].EventType == WINDOW_BUFFER_SIZE_EVENT) {
			if (tty_size(tp->out, &ws) == 0 &&
			    (ws.ws_col != tp->shared->ws.ws_col ||
			    ws.ws_row != tp->shared->ws.ws_row)) {
				tp->shared->ws = ws;
				win32_signal_deliver(SIGWINCH);
			}
			continue;
		}
		if (records[i].EventType != KEY_EVENT ||
		    !records[i].Event.KeyEvent.bKeyDown)
			continue;
		wc[0] = records[i].Event.KeyEvent.uChar.UnicodeChar;
		if (wc[0] == 0) {
			/* NUL comes as Ctrl+Space or Ctrl+@ (Ctrl+2), no char. */
			key = &records[i].Event.KeyEvent;
			if ((key->dwControlKeyState &
			    (LEFT_CTRL_PRESSED|RIGHT_CTRL_PRESSED)) &&
			    (key->wVirtualKeyCode == VK_SPACE ||
			    key->wVirtualKeyCode == '2') && len < sizeof buf)
				buf[len++] = '\0';
			continue;
		}
		if (IS_HIGH_SURROGATE(wc[0])) {
			high = wc[0];
			continue;
		}
		nw = 1;
		if (IS_LOW_SURROGATE(wc[0]) && high != 0) {
			wc[1] = wc[0];
			wc[0] = high;
			nw = 2;
		}
		high = 0;
		if (wc[0] == '\r' && (tp->shared->tio.c_iflag & ICRNL))
			wc[0] = '\n';
		for (j = 0; j < records[i].Event.KeyEvent.wRepeatCount; j++) {
			if (len + 8 > sizeof buf)
				break;
			k = WideCharToMultiByte(CP_UTF8, 0, wc, nw, buf + len,
			    (int)(sizeof buf - len), NULL, NULL);
			if (k > 0)
				len += k;
		}
	}
	tty_send(tp, buf, len);
}

/*
 * Send lines as the console edits them, until end of file: ^D on an empty
 * line, as on a Unix tty.
 */
static void
tty_read_lines(struct tty_proxy *tp)
{
	CONSOLE_READCONSOLE_CONTROL	 control;
	wchar_t				 wc[2048], high = 0;
	char				 buf[nitems(wc) * 3];
	DWORD				 n, i, used;
	int				 len, off, sent, eof;

	memset(&control, 0, sizeof control);
	control.nLength = sizeof control;
	control.dwCtrlWakeupMask = 1 << 0x04;
	for (;;) {
		used = 0;
		if (high != 0)
			wc[used++] = high;
		high = 0;
		SetLastError(ERROR_SUCCESS);
		if (!ReadConsoleW(tp->in, wc + used, nitems(wc) - used, &n,
		    &control))
			break;
		if (n == 0) {
			/* ^C is a signal and drops the line. */
			if (GetLastError() == ERROR_OPERATION_ABORTED)
				continue;
			break;
		}
		n += used;
		eof = 0;
		for (i = used = 0; i < n; i++) {
			if (wc[i] == 0x04)
				eof = 1;
			else if (wc[i] != '\r')
				wc[used++] = wc[i];
		}
		if (used == 0) {
			if (eof)
				break;
			continue;
		}
		if (IS_HIGH_SURROGATE(wc[used - 1]))
			high = wc[--used];
		len = WideCharToMultiByte(CP_UTF8, 0, wc, used, buf,
		    sizeof buf, NULL, NULL);
		for (off = 0; off < len; off += sent) {
			sent = send((SOCKET)tp->thread_end, buf + off,
			    len - off, 0);
			if (sent <= 0)
				return;
		}
	}
	shutdown((SOCKET)tp->thread_end, SD_SEND);
}

/*
 * Input is left on the console until the server reads it. For an attached
 * client that is when it makes the terminal raw. A control mode client's
 * terminal is raw already with -CC, which the client sees to before passing
 * the console, and stays in line mode with -C.
 */
static DWORD WINAPI
tty_reader(void *arg)
{
	struct tty_proxy	*tp = arg;
	HANDLE			 wait[2];
	struct termios		 tio;
	DWORD			 r, timeout;
	ULONGLONG		 age;
	int			 raw = tty_self_raw;

	wait[0] = tp->event;
	wait[1] = tp->in;
	for (;;) {
		timeout = INFINITE;
		if (tp->heldlen != 0) {
			age = GetTickCount64() - tp->held_at;
			timeout = age >= TTY_HOLD_MS ? 0 : TTY_HOLD_MS - age;
		}
		r = WaitForMultipleObjects(raw ? 2 : 1, wait, FALSE, timeout);
		if (r == WAIT_TIMEOUT) {
			tty_flush_held(tp);
			continue;
		}
		if (r == WAIT_OBJECT_0) {
			tio = tp->shared->tio;
			tty_apply(&tio);
			raw = !(tio.c_lflag & ICANON);
			if (!raw && tp->shared->lines) {
				tty_read_lines(tp);
				break;
			}
			continue;
		}
		if (r == WAIT_OBJECT_0 + 1) {
			tty_input(tp);
			continue;
		}
		break;
	}
	return (0);
}

/*
 * Duplicate the section and event into the server, so it needs neither the
 * section's name, which is private to this session (an SSH login is in
 * session 0), nor PROCESS_DUP_HANDLE on this process, which an unelevated
 * server lacks on an elevated client. If the server cannot be opened (an
 * elevated one, from an unelevated client) it pulls them as before.
 */
static void
tty_push(struct tty_proxy *tp, struct win32_fdpass *rec, DWORD pid)
{
	HANDLE	process, section, event;

	if ((process = OpenProcess(PROCESS_DUP_HANDLE, FALSE, pid)) == NULL)
		return;
	if (DuplicateHandle(GetCurrentProcess(), tp->section, process,
	    &section, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
		if (DuplicateHandle(GetCurrentProcess(), tp->event, process,
		    &event, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
			rec->section_handle = (uint64_t)(uintptr_t)section;
			rec->event = (uint64_t)(uintptr_t)event;
			rec->pushed = 1;
		} else
			DuplicateHandle(process, section, NULL, NULL, 0, FALSE,
			    DUPLICATE_CLOSE_SOURCE);
	}
	CloseHandle(process);
}

/*
 * A console fd is being passed to the server: start a proxy and return the
 * socket to duplicate into the server, filling in the record. Any other
 * CRT fd gets a plain bridge.
 */
SOCKET
win32_tty_export(int fd, struct win32_fdpass *rec, DWORD pid)
{
	struct tty_proxy	*tp;
	HANDLE			 h;
	int			 pair[2], lazy, tries;
	ULONG			 n;
	char			*name;
	wchar_t			 event[80];

	h = tty_handle(fd);
	if (!tty_is_console(h)) {
		if ((fd = win32_bridge_fd(fd, &lazy)) == -1)
			return (INVALID_SOCKET);
		rec->kind = lazy ? WIN32_FDPASS_LAZY : WIN32_FDPASS_SOCKET;
		return ((SOCKET)fd);
	}
	if (win32_socketpair(pair) != 0)
		return (INVALID_SOCKET);

	tp = xcalloc(1, sizeof *tp);
	tp->peer = pair[0];
	tp->thread_end = pair[1];
	if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(),
	    &tp->in, 0, FALSE, DUPLICATE_SAME_ACCESS))
		tp->in = INVALID_HANDLE_VALUE;
	tp->out = CreateFileW(L"CONOUT$", GENERIC_READ|GENERIC_WRITE,
	    FILE_SHARE_READ|FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);

	/*
	 * Local\ is shared by every account in this session, so the name is
	 * random and one that already exists was made by someone else.
	 */
	for (tries = 0;; tries++) {
		if (tries == 8 || !RtlGenRandom(&n, sizeof n))
			fatalx("no console section name");
		swprintf(rec->section, nitems(rec->section),
		    L"Local\\tmux-tty-%lu-%lu", GetCurrentProcessId(), n);
		tp->section = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL,
		    PAGE_READWRITE, 0, sizeof *tp->shared, rec->section);
		if (tp->section == NULL)
			fatalx("CreateFileMapping failed");
		if (GetLastError() == ERROR_ALREADY_EXISTS) {
			CloseHandle(tp->section);
			continue;
		}
		/*
		 * Named only so the server can check a pushed handle is
		 * this one.
		 */
		swprintf(event, nitems(event), L"%ls-event", rec->section);
		tp->event = CreateEventW(NULL, FALSE, FALSE, event);
		if (tp->event == NULL || GetLastError() != ERROR_ALREADY_EXISTS)
			break;
		CloseHandle(tp->event);
		CloseHandle(tp->section);
	}
	tp->shared = MapViewOfFile(tp->section, FILE_MAP_ALL_ACCESS, 0, 0,
	    sizeof *tp->shared);
	tty_current(&tp->shared->tio);
	if (tty_size(tp->out, &tp->shared->ws) != 0) {
		tp->shared->ws.ws_col = 80;
		tp->shared->ws.ws_row = 24;
	}

	rec->kind = WIN32_FDPASS_TTY;
	rec->event_pid = GetCurrentProcessId();
	rec->event = (uint64_t)(uintptr_t)tp->event;
	tty_push(tp, rec, pid);
	name = ttyname(fd);
	strlcpy(rec->ttyname, name == NULL ? "" : name, sizeof rec->ttyname);

	/* Output always interprets VT; input waits for the server. */
	tty_save();
	if (tty_saved) {
		SetConsoleMode(tty_saved_out_h, tty_saved_out|
		    ENABLE_PROCESSED_OUTPUT|ENABLE_VIRTUAL_TERMINAL_PROCESSING);
		SetConsoleOutputCP(CP_UTF8);
	}

	tp->writer = CreateThread(NULL, 0, tty_writer, tp, 0, NULL);
	if (tty_is_input(tp->in)) {
		tp->reader = CreateThread(NULL, 0, tty_reader, tp, 0, NULL);
		tty_stdin = tp;
	}
	AcquireSRWLockExclusive(&tty_lock);
	tp->next = tty_proxies;
	tty_proxies = tp;
	ReleaseSRWLockExclusive(&tty_lock);
	return ((SOCKET)tp->peer);
}

/*
 * Does a counted string (an NtQueryObject answer) end with s? winternl.h
 * needs macros win32-platform.h removes, so the structure is declared here.
 */
struct tty_ustring {
	USHORT	 length;
	USHORT	 maximum;
	wchar_t	*buffer;
};
static int
tty_ends_with(const struct tty_ustring *us, const wchar_t *s)
{
	size_t	n = wcslen(s), len = us->length / sizeof (wchar_t);

	return (len >= n && wmemcmp(us->buffer + len - n, s, n) == 0);
}

/* Is h an object of this type whose name ends with this one? */
static int
tty_handle_is(HANDLE h, const wchar_t *type, const wchar_t *name)
{
	LONG	(NTAPI *query)(HANDLE, int, void *, ULONG, ULONG *);
	union {
		struct tty_ustring	 us;
		char			 buf[1024];
	}				 info;
	ULONG				 len;

	query = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
	    "NtQueryObject");
	if (query == NULL || query(h, 2 /* ObjectTypeInformation */, &info,
	    sizeof info, &len) != 0 ||
	    info.us.length != wcslen(type) * sizeof (wchar_t) ||
	    !tty_ends_with(&info.us, type))
		return (0);
	return (query(h, 1 /* ObjectNameInformation */, &info, sizeof info,
	    &len) == 0 && tty_ends_with(&info.us, name));
}

/*
 * Take the section and event a client pushed into this process. The values
 * come from the client, so each must be the object the client named: of the
 * right type, with the name the client made, which holds the pid of the
 * socket's peer. Anything else is left alone: it may be this process's own
 * handle, or another client's.
 */
static void
tty_take_pushed(struct tty_remote *tr, const struct win32_fdpass *rec,
    DWORD pid)
{
	HANDLE	 section = (HANDLE)(uintptr_t)rec->section_handle;
	HANDLE	 event = (HANDLE)(uintptr_t)rec->event;
	wchar_t	 prefix[64], name[80], event_name[96];
	size_t	 n;

	swprintf(prefix, nitems(prefix), L"Local\\tmux-tty-%lu-", pid);
	n = wcslen(prefix);
	if (wmemchr(rec->section, L'\0', nitems(rec->section)) == NULL ||
	    wcsncmp(rec->section, prefix, n) != 0 ||
	    wcsspn(rec->section + n, L"0123456789") !=
	    wcslen(rec->section + n)) {
		log_debug("%s: bad section name for %s", __func__, tr->name);
		return;
	}
	swprintf(name, nitems(name), L"\\%ls", rec->section + 6);
	swprintf(event_name, nitems(event_name), L"%ls-event", name);
	if (!tty_handle_is(section, L"Section", name) ||
	    !tty_handle_is(event, L"Event", event_name)) {
		log_debug("%s: bad pushed handles for %s", __func__, tr->name);
		return;
	}
	log_debug("%s: pushed handles for %s", __func__, tr->name);
	tr->section = section;
	tr->shared = MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0,
	    sizeof *tr->shared);
	tr->event = event;
}

/* A terminal socket arrived from a client: remember what goes with it. */
void
win32_tty_import(int fd, const struct win32_fdpass *rec, DWORD pid)
{
	struct tty_remote	*tr;
	HANDLE			 process;

	tr = xcalloc(1, sizeof *tr);
	tr->fd = fd;
	strlcpy(tr->name, rec->ttyname, sizeof tr->name);
	if (rec->pushed)
		tty_take_pushed(tr, rec, pid);
	else {
		tr->section = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE,
		    rec->section);
		if (tr->section != NULL)
			tr->shared = MapViewOfFile(tr->section,
			    FILE_MAP_ALL_ACCESS, 0, 0, sizeof *tr->shared);
		process = OpenProcess(PROCESS_DUP_HANDLE, FALSE,
		    rec->event_pid);
		if (process != NULL) {
			DuplicateHandle(process, (HANDLE)(uintptr_t)rec->event,
			    GetCurrentProcess(), &tr->event, 0, FALSE,
			    DUPLICATE_SAME_ACCESS);
			CloseHandle(process);
		}
	}
	if (tr->shared == NULL) {
		log_debug("%s: no shared section for %s", __func__, tr->name);
		if (tr->section != NULL)
			CloseHandle(tr->section);
		if (tr->event != NULL)
			CloseHandle(tr->event);
		free(tr);
		return;
	}
	AcquireSRWLockExclusive(&tty_lock);
	tr->next = tty_remotes;
	tty_remotes = tr;
	ReleaseSRWLockExclusive(&tty_lock);
}

/* The socket is being closed: forget it. */
void
win32_tty_close(int fd)
{
	struct tty_remote	*tr, **trp;

	AcquireSRWLockExclusive(&tty_lock);
	for (trp = &tty_remotes; (tr = *trp) != NULL; trp = &tr->next) {
		if (tr->fd == fd)
			break;
	}
	if (tr != NULL)
		*trp = tr->next;
	ReleaseSRWLockExclusive(&tty_lock);
	if (tr == NULL)
		return;
	UnmapViewOfFile(tr->shared);
	CloseHandle(tr->section);
	if (tr->event != NULL)
		CloseHandle(tr->event);
	free(tr);
}

/* The server is about to read a client's terminal without making it raw. */
void
win32_tty_read_lines(int fd)
{
	struct tty_remote	*tr;

	if ((tr = tty_remote(fd)) == NULL)
		return;
	InterlockedExchange(&tr->shared->lines, 1);
	if (tr->event != NULL)
		SetEvent(tr->event);
}

/*
 * The socket this process's console input goes to once passed to the server,
 * or -1. Starts reading it if the server did not.
 */
int
win32_tty_input(void)
{
	if (tty_stdin == NULL)
		return (-1);
	if (InterlockedExchange(&tty_stdin->shared->lines, 1) == 0)
		SetEvent(tty_stdin->event);
	return (tty_stdin->peer);
}

int
isatty(int fd)
{
	if (win32_fd_is_socket(fd))
		return (tty_remote(fd) != NULL);
	return (tty_is_console(tty_handle(fd)));
}

/*
 * A console's name: a pane's tty name if this is a pane's console (from
 * the environment, win32-pty.c), else one per console (its window), not
 * per process, as a tty's name is the same for every process using it.
 */
char *
ttyname(int fd)
{
	static char		 name[32];
	struct tty_remote	*tr;
	const char		*pane;

	if (win32_fd_is_socket(fd)) {
		if ((tr = tty_remote(fd)) == NULL) {
			errno = ENOTTY;
			return (NULL);
		}
		strlcpy(name, tr->name, sizeof name);
		return (name);
	}
	if (!tty_is_console(tty_handle(fd))) {
		errno = ENOTTY;
		return (NULL);
	}
	if ((pane = getenv(WIN32_TTY_ENV)) != NULL && *pane != '\0') {
		strlcpy(name, pane, sizeof name);
		return (name);
	}
	snprintf(name, sizeof name, "/dev/cons%llu",
	    (unsigned long long)(uintptr_t)GetConsoleWindow());
	return (name);
}

int
tcgetattr(int fd, struct termios *tio)
{
	struct tty_remote	*tr;

	if (win32_fd_is_socket(fd)) {
		if ((tr = tty_remote(fd)) == NULL) {
			errno = ENOTTY;
			return (-1);
		}
		*tio = tr->shared->tio;
		return (0);
	}
	if (!tty_is_console(tty_handle(fd))) {
		errno = ENOTTY;
		return (-1);
	}
	tty_current(tio);
	return (0);
}

int
tcsetattr(int fd, int action, const struct termios *tio)
{
	struct tty_remote	*tr;

	if (win32_fd_is_socket(fd)) {
		if ((tr = tty_remote(fd)) == NULL) {
			errno = ENOTTY;
			return (-1);
		}
		tr->shared->tio = *tio;
		InterlockedIncrement(&tr->shared->seq);
		if (tr->event != NULL)
			SetEvent(tr->event);
		return (0);
	}
	if (!tty_is_console(tty_handle(fd))) {
		errno = ENOTTY;
		return (-1);
	}
	tty_apply(tio);
	tty_self_raw = !(tio->c_lflag & ICANON);
	return (0);
}

int
win32_tty_winsize(int fd, struct winsize *ws)
{
	struct tty_remote	*tr;

	if (win32_fd_is_socket(fd)) {
		if ((tr = tty_remote(fd)) == NULL) {
			errno = ENOTTY;
			return (-1);
		}
		*ws = tr->shared->ws;
		return (0);
	}
	tty_save();
	if (!tty_is_console(tty_handle(fd)) || !tty_saved ||
	    tty_size(tty_saved_out_h, ws) != 0) {
		errno = ENOTTY;
		return (-1);
	}
	return (0);
}

/* Console input is consumed as it arrives; there is nothing to flush. */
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
