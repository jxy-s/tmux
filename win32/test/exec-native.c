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
 * exec-native <program> [args...]: run a Cygwin-runtime program from a
 * native parent and exit with its status. For the regress runner, which
 * runs an MSYS2 python3 from Git Bash: started directly by Git's runtime,
 * a program linking another installation's msys-2.0.dll inherits Git's
 * runtime state (its mount table) and misresolves paths. Arguments are
 * quoted by Cygwin's rules: inside double quotes, backslash and quote are
 * escaped.
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

int
wmain(int argc, wchar_t **argv)
{
	STARTUPINFOW		 si;
	PROCESS_INFORMATION	 pi;
	wchar_t			*line, *out;
	const wchar_t		*cp;
	size_t			 size = 1;
	DWORD			 status = 1;
	int			 i;

	if (argc < 2) {
		fwprintf(stderr, L"usage: exec-native program [args]\n");
		return (2);
	}
	for (i = 1; i < argc; i++)
		size += 3 + 2 * wcslen(argv[i]);
	if ((line = out = malloc(size * sizeof *line)) == NULL)
		return (125);
	for (i = 1; i < argc; i++) {
		if (i != 1)
			*out++ = L' ';
		*out++ = L'"';
		for (cp = argv[i]; *cp != L'\0'; cp++) {
			if (*cp == L'\\' || *cp == L'"')
				*out++ = L'\\';
			*out++ = *cp;
		}
		*out++ = L'"';
	}
	*out = L'\0';

	memset(&si, 0, sizeof si);
	si.cb = sizeof si;
	if (!CreateProcessW(NULL, line, NULL, NULL, TRUE, 0, NULL, NULL, &si,
	    &pi)) {
		fwprintf(stderr, L"exec-native: cannot run %ls: %lu\n", argv[1],
		    GetLastError());
		return (127);
	}
	CloseHandle(pi.hThread);
	WaitForSingleObject(pi.hProcess, INFINITE);
	GetExitCodeProcess(pi.hProcess, &status);
	CloseHandle(pi.hProcess);
	free(line);
	return ((int)status);
}
