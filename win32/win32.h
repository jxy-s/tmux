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

#ifndef WIN32_H
#define WIN32_H

/* Internal interfaces between the win32/ units. */

/* win32-daemon.c */
int	 win32_daemon_replaying(void);
int	 win32_daemon_socketpair(int[2]);
void	 win32_daemon_pair(int[2]);
void	 win32_daemon_listened(void);

/* win32-fdpass.c: a descriptor in flight (in-band, see there). */
/* argv[1] of the stand-in for a program that cannot be started. */
#define WIN32_EXEC_FAILED	"--win32-exec-failed"

#define WIN32_FDPASS_SOCKET	0
#define WIN32_FDPASS_TTY	1
#define WIN32_FDPASS_LAZY	2	/* a lazy bridge: arm before reading */
struct win32_fdpass {
	uint32_t		kind;
	uint32_t		event_pid;	/* owner of event */
	uint64_t		event;		/* tty: tio changed */
	uint64_t		section_handle;	/* tty: pushed shared state */
	uint32_t		pushed;		/* tty: handles are the peer's */
	WSAPROTOCOL_INFOW	info;
	char			ttyname[32];
	wchar_t			section[64];	/* tty: shared state */
};
void	 win32_fdpass_close(int);
void	 win32_fdpass_peer(int, DWORD);

/* win32-error.c */
void	 win32_set_errno_win(void);
void	 win32_set_errno_wsa(void);
int	 win32_errno_from_win(DWORD);
void	 win32_ignore_parameter(const wchar_t *, const wchar_t *,
	     const wchar_t *, unsigned int, uintptr_t);

/* win32-fd.c */
int	 win32_fd_is_socket(int);
int	 win32_fd_socket(SOCKET);
int	 win32_fd_crt(int);
int	 win32_fd_nonblocking(int);

/* win32-event.c */
void	 win32_bridge_close(int);
int	 win32_bridge_fd(int, int *);
int	 win32_bridge_input(int);
void	 win32_bridge_lazy(int);
int	 win32_bridge_unlazy(int);

/* win32-path.c */
const char *win32_git_root(void);
const char *win32_path(const char *, char *, size_t);
const char *win32_path_msys(const char *, char *, size_t);
int	 win32_is_cygwin_program(const char *);
void	 win32_path_keep_cwd(void);
const char *win32_path_cwd(void);
const char *win32_temp_dir(void);
const char *win32_profile_dir(void);

/* win32-pty.c */
struct pty;
#define WIN32_TTY_ENV	"TMUX_WIN32_TTY"
struct pty *win32_pty_prepare(const struct winsize *, struct win32_spawn *,
	     struct environ *);
int	 win32_pty_started(struct pty *, pid_t, char *, size_t);
int	 win32_pty_is(int);
int	 win32_pty_resize(int, const struct winsize *);
void	 win32_pty_close(int);
HANDLE	 win32_pty_job(int);

/* win32-signal.c */
void	 win32_signal_event_set(struct event *, int, short,
	     void (*)(int, short, void *), void *);
void	 win32_signal_deliver(int);

/* win32-socket.c */
int	 win32_socketpair(int[2]);

/* win32-tty.c */
SOCKET	 win32_tty_export(int, struct win32_fdpass *, DWORD);
void	 win32_tty_import(int, const struct win32_fdpass *, DWORD);
void	 win32_tty_close(int);
void	 win32_tty_read_lines(int);
int	 win32_tty_input(void);
int	 win32_tty_winsize(int, struct winsize *);

/* win32-user.c */
uid_t	 win32_sid_id(PSID);
PSID	 win32_id_sid(uid_t);
int	 win32_token_ids(HANDLE, uid_t *, gid_t *);
void	 win32_grant_self_query(void);
int	 win32_protect_path(const char *, int);

#endif
