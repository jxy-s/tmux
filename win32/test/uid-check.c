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
 * uid-check SID...: print "SID id" for each SID string, as tmux maps it
 * (win32_sid_id), to compare with Cygwin's mkpasswd and mkgroup.
 */

#include <sys/types.h>

#include <sddl.h>
#include <stdio.h>

#include "tmux.h"
#include "../win32.h"

/* win32-user.c's other callees; the id mapping never reaches them. */
void fatal(const char *fmt, ...) { abort(); }
void fatalx(const char *fmt, ...) { abort(); }
int win32_errno_from_win(DWORD error) { return (EINVAL); }
void win32_set_errno_win(void) { errno = EINVAL; }
int win32_fd_is_socket(int fd) { return (0); }
const char *win32_login_shell(void) { return ("sh"); }
const char *win32_profile_dir(void) { return (NULL); }
void win32_slashes(char *s) { }
const char *win32_path(const char *p, char *b, size_t n) { return (p); }
void explicit_bzero(void *p, size_t n) { SecureZeroMemory(p, n); }
int getpagesize(void) { return (4096); }

int
main(int argc, char **argv)
{
	PSID	sid;
	int	i;

	for (i = 1; i < argc; i++) {
		if (!ConvertStringSidToSidA(argv[i], &sid)) {
			printf("%s invalid\n", argv[i]);
			continue;
		}
		printf("%s %lu\n", argv[i], (u_long)win32_sid_id(sid));
		LocalFree(sid);
	}
	return (0);
}
