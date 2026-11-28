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
 * The terminfo calls tty-term.c makes, answered from built-in tables
 * (terminfo-table.h), as there is no terminfo database on Windows. Every
 * client runs on a Windows console, which draws the same VT dialect
 * whatever TERM says, but its input comes from the terminal on the other
 * side: a tmux client in a tmux pane gets the keys of tmux-256color (Home
 * is \033[1~, not xterm's \033OH). So TERM picks the table; an unknown
 * one gets xterm-256color, the console's own.
 */

#include <sys/types.h>

#include <ctype.h>
#include <curses.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <term.h>

#include "tmux.h"

enum terminfo_type {
	TERMINFO_FLAG,
	TERMINFO_NUMBER,
	TERMINFO_STRING
};

struct terminfo_entry {
	const char		*name;
	enum terminfo_type	 type;
	int			 number;
	const char		*string;
};

struct terminfo_table {
	const char			*name;
	const struct terminfo_entry	*entries;
	u_int				 n;
};

#include "terminfo-table.h"

static const struct terminfo_table	*terminfo_current = &terminfo_tables[0];

struct term {
	int	unused;
};

TERMINAL		*cur_term;
static TERMINAL		 terminfo_term;

static const struct terminfo_entry *
terminfo_find(const char *name, enum terminfo_type type)
{
	const struct terminfo_entry	*te = terminfo_current->entries;
	u_int				 i;

	for (i = 0; i < terminfo_current->n; i++) {
		if (te[i].type == type && strcmp(te[i].name, name) == 0)
			return (&te[i]);
	}
	return (NULL);
}

int
setupterm(const char *term, int fd, int *errret)
{
	u_int	i;

	terminfo_current = &terminfo_tables[0];
	for (i = 0; term != NULL && i < nitems(terminfo_tables); i++) {
		if (strcmp(terminfo_tables[i].name, term) == 0) {
			terminfo_current = &terminfo_tables[i];
			break;
		}
	}
	cur_term = &terminfo_term;
	if (errret != NULL)
		*errret = 1;
	return (OK);
}

int
del_curterm(TERMINAL *t)
{
	if (t == cur_term)
		cur_term = NULL;
	return (OK);
}

char *
tigetstr(const char *name)
{
	const struct terminfo_entry	*te;

	if ((te = terminfo_find(name, TERMINFO_STRING)) == NULL)
		return (NULL);
	return ((char *)te->string);
}

int
tigetnum(const char *name)
{
	const struct terminfo_entry	*te;

	if ((te = terminfo_find(name, TERMINFO_NUMBER)) == NULL)
		return (-1);
	return (te->number);
}

/*
 * As ncurses: 0 for a standard flag that the entry lacks, -1 for an extended
 * one (tmux takes any other value as present). The standard flags here are
 * those tmux asks for.
 */
int
tigetflag(const char *name)
{
	if (terminfo_find(name, TERMINFO_FLAG) != NULL)
		return (1);
	if (strcmp(name, "am") == 0 || strcmp(name, "bce") == 0)
		return (0);
	return (-1);
}

/*
 * Parameterized string expansion, after ncurses tparm(3): a stack machine
 * over the %-language in terminfo(5).
 */

#define TPARM_NPARAMS	9
#define TPARM_STACK	32

struct tparm_value {
	int		 is_string;
	int		 number;
	const char	*string;
};

struct tparm_state {
	struct tparm_value	 stack[TPARM_STACK];
	int			 depth;
	char			*out;
	size_t			 outlen;
	size_t			 outsize;
};

static int	tparm_static_vars[26];

static void
tparm_add(struct tparm_state *ts, const char *s, size_t len)
{
	if (ts->outlen + len + 1 > ts->outsize) {
		ts->outsize = (ts->outlen + len + 1) * 2;
		ts->out = xrealloc(ts->out, ts->outsize);
	}
	memcpy(ts->out + ts->outlen, s, len);
	ts->outlen += len;
	ts->out[ts->outlen] = '\0';
}

static void
tparm_push_number(struct tparm_state *ts, int n)
{
	if (ts->depth < TPARM_STACK) {
		ts->stack[ts->depth].is_string = 0;
		ts->stack[ts->depth].number = n;
		ts->stack[ts->depth].string = NULL;
		ts->depth++;
	}
}

static void
tparm_push_string(struct tparm_state *ts, const char *s)
{
	if (ts->depth < TPARM_STACK) {
		ts->stack[ts->depth].is_string = 1;
		ts->stack[ts->depth].number = 0;
		ts->stack[ts->depth].string = s;
		ts->depth++;
	}
}

static int
tparm_pop_number(struct tparm_state *ts)
{
	if (ts->depth == 0)
		return (0);
	ts->depth--;
	if (ts->stack[ts->depth].is_string)
		return (0);
	return (ts->stack[ts->depth].number);
}

static const char *
tparm_pop_string(struct tparm_state *ts)
{
	const char	*s;

	if (ts->depth == 0)
		return ("");
	ts->depth--;
	if (!ts->stack[ts->depth].is_string)
		return ("");
	s = ts->stack[ts->depth].string;
	if (s == NULL)
		return ("");
	return (s);
}

/*
 * Skip from just after %t or %e to the matching %e (if else_ok) or %;,
 * returning the position after it.
 */
static const char *
tparm_skip(const char *cp, int else_ok)
{
	int	level = 0;

	while (*cp != '\0') {
		if (*cp++ != '%')
			continue;
		if (*cp == '\0')
			break;
		switch (*cp++) {
		case '?':
			level++;
			break;
		case ';':
			if (level == 0)
				return (cp);
			level--;
			break;
		case 'e':
			if (level == 0 && else_ok)
				return (cp);
			break;
		}
	}
	return (cp);
}

static void
tparm_format(struct tparm_state *ts, const char **cpp)
{
	const char	*cp = *cpp, *s;
	char		 fmt[32], buf[64], c, *copy;
	size_t		 fmtlen = 1;
	int		 len;

	/* %[[:]flags][width[.precision]][doxXs] */
	fmt[0] = '%';
	if (*cp == ':')
		cp++;
	while (*cp != '\0' && strchr("-+# ", *cp) != NULL &&
	    fmtlen < sizeof fmt - 8)
		fmt[fmtlen++] = *cp++;
	while ((isdigit((u_char)*cp) || *cp == '.') && fmtlen < sizeof fmt - 8)
		fmt[fmtlen++] = *cp++;
	c = *cp;
	if (c == '\0') {
		*cpp = cp;
		return;
	}
	if (strchr("doxXs", c) == NULL) {
		/* ncurses drops an unknown conversion character. */
		*cpp = cp + 1;
		return;
	}
	*cpp = cp + 1;
	fmt[fmtlen++] = c;
	fmt[fmtlen] = '\0';

	if (c == 's') {
		s = tparm_pop_string(ts);
		len = snprintf(NULL, 0, fmt, s);
		if (len < 0)
			return;
		copy = xmalloc(len + 1);
		snprintf(copy, len + 1, fmt, s);
		tparm_add(ts, copy, len);
		free(copy);
	} else {
		len = snprintf(buf, sizeof buf, fmt, tparm_pop_number(ts));
		if (len > 0 && (size_t)len < sizeof buf)
			tparm_add(ts, buf, len);
	}
}

static int
tparm_binary(int c, int x, int y)
{
	switch (c) {
	case '+':
		return (x + y);
	case '-':
		return (x - y);
	case '*':
		return (x * y);
	case '/':
		return (y == 0 ? 0 : x / y);
	case 'm':
		return (y == 0 ? 0 : x % y);
	case '&':
		return (x & y);
	case '|':
		return (x | y);
	case '^':
		return (x ^ y);
	case '=':
		return (x == y);
	case '>':
		return (x > y);
	case '<':
		return (x < y);
	case 'A':
		return (x && y);
	case 'O':
		return (x || y);
	}
	return (0);
}

static char *
tparm_expand(const char *str, struct tparm_value *params)
{
	static struct tparm_state	 ts;
	int				 dynamic_vars[26];
	const char			*cp = str;
	char				 c, ch;
	int				 x, y, i;

	memset(dynamic_vars, 0, sizeof dynamic_vars);
	ts.depth = 0;
	ts.outlen = 0;
	tparm_add(&ts, "", 0);

	while (*cp != '\0') {
		if (*cp != '%') {
			tparm_add(&ts, cp++, 1);
			continue;
		}
		cp++;
		switch (c = *cp++) {
		case '\0':
			cp--;
			break;
		case '%':
			tparm_add(&ts, "%", 1);
			break;
		case 'c':
			/* ncurses writes NUL as 0200, as in compiled entries. */
			ch = tparm_pop_number(&ts);
			if (ch == '\0')
				ch = (char)0x80;
			tparm_add(&ts, &ch, 1);
			break;
		case 'p':
			i = *cp - '1';
			if (*cp != '\0')
				cp++;
			if (i < 0 || i >= TPARM_NPARAMS)
				break;
			if (params[i].is_string)
				tparm_push_string(&ts, params[i].string);
			else
				tparm_push_number(&ts, params[i].number);
			break;
		case 'P':
			if (islower((u_char)*cp))
				dynamic_vars[*cp - 'a'] = tparm_pop_number(&ts);
			else if (isupper((u_char)*cp))
				tparm_static_vars[*cp - 'A'] =
				    tparm_pop_number(&ts);
			if (*cp != '\0')
				cp++;
			break;
		case 'g':
			if (islower((u_char)*cp))
				tparm_push_number(&ts, dynamic_vars[*cp - 'a']);
			else if (isupper((u_char)*cp))
				tparm_push_number(&ts,
				    tparm_static_vars[*cp - 'A']);
			if (*cp != '\0')
				cp++;
			break;
		case '\'':
			if (*cp == '\0')
				break;
			tparm_push_number(&ts, (u_char)*cp++);
			if (*cp == '\'')
				cp++;
			break;
		case '{':
			x = 0;
			while (isdigit((u_char)*cp))
				x = x * 10 + (*cp++ - '0');
			if (*cp == '}')
				cp++;
			tparm_push_number(&ts, x);
			break;
		case 'l':
			x = (int)strlen(tparm_pop_string(&ts));
			tparm_push_number(&ts, x);
			break;
		case '+':
		case '-':
		case '*':
		case '/':
		case 'm':
		case '&':
		case '|':
		case '^':
		case '=':
		case '>':
		case '<':
		case 'A':
		case 'O':
			y = tparm_pop_number(&ts);
			x = tparm_pop_number(&ts);
			tparm_push_number(&ts, tparm_binary(c, x, y));
			break;
		case '!':
			tparm_push_number(&ts, !tparm_pop_number(&ts));
			break;
		case '~':
			tparm_push_number(&ts, ~tparm_pop_number(&ts));
			break;
		case 'i':
			if (!params[0].is_string)
				params[0].number++;
			if (!params[1].is_string)
				params[1].number++;
			break;
		case '?':
		case ';':
			break;
		case 't':
			if (!tparm_pop_number(&ts))
				cp = tparm_skip(cp, 1);
			break;
		case 'e':
			cp = tparm_skip(cp, 0);
			break;
		default:
			cp--;
			tparm_format(&ts, &cp);
			break;
		}
	}
	return (ts.out);
}

char *
tiparm_s(int expected, int mask, const char *str, ...)
{
	struct tparm_value	params[TPARM_NPARAMS];
	va_list			ap;
	int			i;

	if (str == NULL || expected < 0 || expected > TPARM_NPARAMS)
		return (NULL);
	memset(params, 0, sizeof params);
	va_start(ap, str);
	for (i = 0; i < expected; i++) {
		if (mask & (1 << i)) {
			params[i].is_string = 1;
			params[i].string = va_arg(ap, const char *);
		} else
			params[i].number = va_arg(ap, int);
	}
	va_end(ap);
	return (tparm_expand(str, params));
}
