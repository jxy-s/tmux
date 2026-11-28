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
 * Checks that regcomp/regexec give POSIX ERE results for the patterns and
 * flags tmux uses (format.c m/r and s/, regsub.c, window-copy.c search).
 */

#include <locale.h>
#include <regex.h>
#include <stdio.h>
#include <string.h>

struct check {
	const char	*pattern;
	int		 cflags;
	const char	*subject;
	int		 match;
	regoff_t	 so;
	regoff_t	 eo;
};

static const struct check checks[] = {
	{ "abc", REG_EXTENDED, "xxabcxx", 1, 2, 5 },
	{ "^a.c$", REG_EXTENDED, "abc", 1, 0, 3 },
	{ "^a.c$", REG_EXTENDED, "abcd", 0, 0, 0 },
	{ "a|b", REG_EXTENDED, "xb", 1, 1, 2 },
	{ "(foo|bar)+", REG_EXTENDED, "zfoobarz", 1, 1, 7 },
	{ "[[:digit:]]{2,3}", REG_EXTENDED, "a12345", 1, 1, 4 },
	{ "[[:space:]]", REG_EXTENDED, "a b", 1, 1, 2 },
	{ "ABC", REG_EXTENDED|REG_ICASE, "xabc", 1, 1, 4 },
	{ "a*", REG_EXTENDED, "baaa", 1, 0, 0 },
	{ "x+$", REG_EXTENDED|REG_NEWLINE, "ax\nb", 1, 1, 2 },
	{ "^b", REG_EXTENDED|REG_NEWLINE, "ax\nb", 1, 3, 4 },
	{ "\xc3\xa9.", REG_EXTENDED, "caf\xc3\xa9\xc3\xa8", 1, 3, 7 },
	{ "(", REG_EXTENDED, "", -1, 0, 0 },
};

int
main(void)
{
	const struct check	*c;
	regex_t			 r;
	regmatch_t		 m[2];
	size_t			 i;
	int			 error, failed = 0;

	setlocale(LC_CTYPE, "en_US.UTF-8");
	for (i = 0; i < sizeof checks / sizeof checks[0]; i++) {
		c = &checks[i];
		error = regcomp(&r, c->pattern, c->cflags);
		if (c->match == -1) {
			if (error == 0) {
				printf("FAIL %zu: /%s/ compiled\n", i, c->pattern);
				failed = 1;
				regfree(&r);
			}
			continue;
		}
		if (error != 0) {
			printf("FAIL %zu: /%s/ did not compile (%d)\n", i,
			    c->pattern, error);
			failed = 1;
			continue;
		}
		error = regexec(&r, c->subject, 2, m, 0);
		if ((error == 0) != c->match ||
		    (error == 0 && (m[0].rm_so != c->so ||
		    m[0].rm_eo != c->eo))) {
			printf("FAIL %zu: /%s/ on \"%s\": %d [%ld,%ld)\n", i,
			    c->pattern, c->subject, error, (long)m[0].rm_so,
			    (long)m[0].rm_eo);
			failed = 1;
		}
		regfree(&r);
	}
	if (!failed)
		printf("ok\n");
	return (failed);
}
