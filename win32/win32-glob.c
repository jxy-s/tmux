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
 * glob(3) for the flags tmux uses (none, or GLOB_NOCHECK). Any path
 * component may hold *, ? or [...]; such a component is matched against
 * the directory's entries with fnmatch, case-insensitively as the file
 * system compares names, with a leading dot only matched explicitly.
 * Separators are forward slashes; backslash escapes, as in POSIX. Results
 * keep the pattern's form (an MSYS-style /tmp stays /tmp); only the file
 * system calls see the native path.
 */

#include <sys/types.h>

#include <errno.h>
#include <fnmatch.h>
#include <glob.h>
#include <string.h>

#include "tmux.h"
#include "win32.h"

static int
glob_magic(const char *s)
{
	return (strpbrk(s, "*?[") != NULL);
}

/* A component without magic, with backslash escapes removed. */
static char *
glob_literal(const char *s, size_t len)
{
	char	*out, *op;
	size_t	 i;

	out = op = xmalloc(len + 1);
	for (i = 0; i < len; i++) {
		if (s[i] == '\\' && i + 1 < len)
			i++;
		*op++ = s[i];
	}
	*op = '\0';
	return (out);
}

static int
glob_exists(const char *path)
{
	char	buf[PATH_MAX];

	return (GetFileAttributesA(win32_path(path, buf, sizeof buf)) !=
	    INVALID_FILE_ATTRIBUTES);
}

static void
glob_add(glob_t *g, const char *path)
{
	g->gl_pathv = xreallocarray(g->gl_pathv, g->gl_pathc + 2,
	    sizeof *g->gl_pathv);
	g->gl_pathv[g->gl_pathc++] = xstrdup(path);
	g->gl_pathv[g->gl_pathc] = NULL;
}

/*
 * Expand the rest of the pattern (rest) below the directory prefix (base,
 * empty or ending in '/').
 */
static void
glob_expand(glob_t *g, const char *base, const char *rest)
{
	WIN32_FIND_DATAW	 fd;
	HANDLE			 h;
	const char		*end, *next, *native;
	char			*component, *search, *name, *path, buf[PATH_MAX];
	wchar_t			*wsearch;
	size_t			 len;
	int			 n;

	while (*rest == '/')
		rest++;
	if (*rest == '\0') {
		if (*base != '\0' && glob_exists(base))
			glob_add(g, base);
		return;
	}
	end = strchr(rest, '/');
	if (end == NULL)
		end = rest + strlen(rest);
	next = end;
	len = end - rest;

	component = xstrndup(rest, len);
	if (!glob_magic(component)) {
		name = glob_literal(rest, len);
		xasprintf(&path, "%s%s%s", base, name, *next == '/' ? "/" : "");
		free(name);
		if (*next == '\0') {
			if (glob_exists(path))
				glob_add(g, path);
		} else
			glob_expand(g, path, next);
		free(path);
		free(component);
		return;
	}

	xasprintf(&search, "%s*", *base == '\0' ? "./" : base);
	native = win32_path(search, buf, sizeof buf);
	n = MultiByteToWideChar(CP_UTF8, 0, native, -1, NULL, 0);
	wsearch = xcalloc(n, sizeof *wsearch);
	MultiByteToWideChar(CP_UTF8, 0, native, -1, wsearch, n);
	free(search);
	h = FindFirstFileW(wsearch, &fd);
	free(wsearch);
	if (h == INVALID_HANDLE_VALUE) {
		free(component);
		return;
	}
	do {
		n = WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, NULL, 0,
		    NULL, NULL);
		name = xmalloc(n);
		WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, n,
		    NULL, NULL);
		if (strcmp(name, ".") != 0 && strcmp(name, "..") != 0 &&
		    fnmatch(component, name, FNM_PERIOD|FNM_CASEFOLD) == 0) {
			if (*next == '\0') {
				xasprintf(&path, "%s%s", base, name);
				glob_add(g, path);
			} else {
				xasprintf(&path, "%s%s/", base, name);
				if (fd.dwFileAttributes &
				    FILE_ATTRIBUTE_DIRECTORY)
					glob_expand(g, path, next);
			}
			free(path);
		}
		free(name);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
	free(component);
}

static int
glob_cmp(const void *a, const void *b)
{
	return (strcmp(*(char *const *)a, *(char *const *)b));
}

int
glob(const char *pattern, int flags, int (*errfunc)(const char *, int),
    glob_t *g)
{
	const char	*base, *rest;

	memset(g, 0, sizeof *g);

	/*
	 * Backslash is the escape character, as in POSIX, so separators must
	 * be forward slashes. A drive ("C:", or "C\:" escaped) is an ordinary
	 * literal component; only a UNC root needs its leading // kept.
	 */
	if (pattern[0] == '/' && pattern[1] == '/') {
		base = "//";
		rest = pattern + 2;
	} else if (pattern[0] == '/') {
		base = "/";
		rest = pattern + 1;
	} else {
		base = "";
		rest = pattern;
	}
	glob_expand(g, base, rest);

	if (g->gl_pathc == 0) {
		if (flags & GLOB_NOCHECK) {
			glob_add(g, pattern);
			return (0);
		}
		return (GLOB_NOMATCH);
	}
	qsort(g->gl_pathv, g->gl_pathc, sizeof *g->gl_pathv, glob_cmp);
	return (0);
}

void
globfree(glob_t *g)
{
	size_t	i;

	for (i = 0; i < g->gl_pathc; i++)
		free(g->gl_pathv[i]);
	free(g->gl_pathv);
	g->gl_pathv = NULL;
	g->gl_pathc = 0;
}
