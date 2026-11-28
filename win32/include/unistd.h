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

#ifndef WIN32_UNISTD_H
#define WIN32_UNISTD_H

#define F_OK	0
#define X_OK	1
#define W_OK	2
#define R_OK	4

#define _SC_OPEN_MAX	1

ssize_t	 read(int, void *, size_t);
ssize_t	 write(int, const void *, size_t);
int	 close(int);
int	 pipe(int[2]);
int	 dup(int);
int	 dup2(int, int);
off_t	 lseek(int, off_t, int);
int	 access(const char *, int);
int	 unlink(const char *);
int	 rmdir(const char *);
int	 chdir(const char *);
char	*getcwd(char *, size_t);
int	 isatty(int);
char	*ttyname(int);
ssize_t	 readlink(const char *, char *, size_t);
int	 symlink(const char *, const char *);
int	 ftruncate(int, off_t);
long	 sysconf(int);
int	 usleep(unsigned int);
unsigned int sleep(unsigned int);

pid_t	 getpid(void);
pid_t	 getppid(void);
uid_t	 getuid(void);
uid_t	 geteuid(void);
gid_t	 getgid(void);
gid_t	 getegid(void);
pid_t	 setsid(void);
int	 setpgid(pid_t, pid_t);
pid_t	 tcgetpgrp(int);
int	 tcsetpgrp(int, pid_t);
char	*getlogin(void);

pid_t	 fork(void);
int	 execl(const char *, const char *, ...);
int	 execvp(const char *, char *const *);
int	 execve(const char *, char *const *, char *const *);

#endif
