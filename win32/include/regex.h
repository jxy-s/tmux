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

#ifndef WIN32_REGEX_H
#define WIN32_REGEX_H

typedef long regoff_t;

typedef struct {
	size_t	 re_nsub;
	void	*re_impl;
} regex_t;

typedef struct {
	regoff_t	rm_so;
	regoff_t	rm_eo;
} regmatch_t;

#define REG_EXTENDED	0x01
#define REG_ICASE	0x02
#define REG_NOSUB	0x04
#define REG_NEWLINE	0x08
#define REG_NOTBOL	0x10
#define REG_NOTEOL	0x20

#define REG_NOMATCH	1
#define REG_BADPAT	2

int	 regcomp(regex_t *, const char *, int);
int	 regexec(const regex_t *, const char *, size_t, regmatch_t *, int);
void	 regfree(regex_t *);
size_t	 regerror(int, const regex_t *, char *, size_t);

#endif
