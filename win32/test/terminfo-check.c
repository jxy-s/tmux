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
 * Reads capability names from stdin and prints each one's raw value and
 * its expansion for several parameter sets, escaped. Built both against
 * the Windows terminfo shim and against ncurses (in WSL, with
 * -lncurses), the two outputs must match.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <curses.h>
#include <term.h>

#ifdef _WIN32
void *
xmalloc(size_t size)
{
	void	*p;

	if ((p = malloc(size)) == NULL)
		abort();
	return (p);
}

void *
xrealloc(void *ptr, size_t size)
{
	if ((ptr = realloc(ptr, size)) == NULL)
		abort();
	return (ptr);
}
#endif

static void
print_escaped(const char *s)
{
	for (; *s != '\0'; s++) {
		if (*s == '\\')
			printf("\\\\");
		else if (isprint((unsigned char)*s))
			putchar(*s);
		else
			printf("\\%03o", (unsigned char)*s);
	}
}

static int
string_mask(const char *s)
{
	char	pat[8];
	int	i, mask = 0;

	for (i = 0; i < 9; i++) {
		snprintf(pat, sizeof pat, "%%p%d%%s", i + 1);
		if (strstr(s, pat) != NULL)
			mask |= 1 << i;
		snprintf(pat, sizeof pat, "%%p%d%%l", i + 1);
		if (strstr(s, pat) != NULL)
			mask |= 1 << i;
	}
	return (mask);
}

static int
param_count(const char *s)
{
	int	n = 0;

	for (; *s != '\0'; s++) {
		if (s[0] == '%' && s[1] == 'p' && s[2] >= '1' && s[2] <= '9' &&
		    s[2] - '0' > n)
			n = s[2] - '0';
	}
	return (n);
}

int
main(void)
{
	static const int	 sets[][9] = {
		{ 0, 0, 0, 0, 0, 0, 0, 0, 0 },
		{ 1, 2, 3, 4, 5, 6, 7, 8, 9 },
		{ 7, 15, 100, 255, 1000, 3, 0, 1, 2 },
		{ 12, 200, 9, 16, 77, 254, 40, 41, 42 },
	};
	static const char	*strs[] = {
		"s1", "c", "hello", "x y", "", "s6", "s7", "s8", "s9"
	};
	const void		*args[9];
	char			 name[64], *s, *out;
	int			 err, mask, n, i, j;

	if (setupterm("xterm-256color", 1, &err) != OK) {
		printf("setupterm failed: %d\n", err);
		return (1);
	}
	while (fgets(name, sizeof name, stdin) != NULL) {
		name[strcspn(name, "\r\n")] = '\0';
		if (*name == '\0')
			continue;
		s = tigetstr(name);
		if (s == NULL || s == (char *)-1) {
			printf("%s: absent\n", name);
			continue;
		}
		printf("%s=", name);
		print_escaped(s);
		putchar('\n');
		mask = string_mask(s);
		n = param_count(s);
		for (i = 0; i < (int)(sizeof sets / sizeof sets[0]); i++) {
			for (j = 0; j < 9; j++) {
				if (mask & (1 << j))
					args[j] = strs[j];
				else
					args[j] = (void *)(long long)sets[i][j];
			}
			out = tiparm_s(n, mask, s,
			    args[0], args[1], args[2], args[3], args[4],
			    args[5], args[6], args[7], args[8]);
			printf("  %d: ", i);
			if (out == NULL)
				printf("(null)");
			else
				print_escaped(out);
			putchar('\n');
		}
	}
	return (0);
}
