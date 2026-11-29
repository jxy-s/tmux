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
 * run-job <seconds> <command> [args...]: run a command in a job object and
 * end everything it left running when it exits or after <seconds>. Exits
 * with the command's status, or 124 if the time ran out (as timeout(1)).
 * For the regress runner: a script that fails or times out leaves tmux
 * servers, panes and consoles behind. The job does not allow breaking
 * away, so tmux's server (which asks to) stays in it.
 */

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* Append one argument quoted for CommandLineToArgvW and Cygwin alike. */
static void
quote(wchar_t *line, size_t size, const wchar_t *arg)
{
	size_t		 n = wcslen(line);
	const wchar_t	*cp;

	if (n != 0 && n + 1 < size)
		line[n++] = L' ';
	if (n + 1 < size)
		line[n++] = L'"';
	for (cp = arg; *cp != L'\0' && n + 3 < size; cp++) {
		/* Only plain arguments are passed: no quotes or backslashes. */
		line[n++] = *cp;
	}
	if (n + 1 < size)
		line[n++] = L'"';
	line[n] = L'\0';
}

int
wmain(int argc, wchar_t **argv)
{
	JOBOBJECT_EXTENDED_LIMIT_INFORMATION	 limit;
	STARTUPINFOW				 si;
	PROCESS_INFORMATION			 pi;
	HANDLE					 job;
	wchar_t					 line[32768];
	DWORD					 ms, status = 1;
	int					 i;

	if (argc < 3) {
		fwprintf(stderr, L"usage: run-job seconds command [args]\n");
		return (2);
	}
	ms = (DWORD)wcstoul(argv[1], NULL, 10) * 1000;
	for (i = 2; i < argc; i++) {
		if (wcspbrk(argv[i], L"\"\\") != NULL) {
			fwprintf(stderr, L"run-job: unsupported argument: %ls\n",
			    argv[i]);
			return (2);
		}
	}

	job = CreateJobObjectW(NULL, NULL);
	if (job == NULL) {
		fwprintf(stderr, L"run-job: CreateJobObject: %lu\n",
		    GetLastError());
		return (125);
	}
	memset(&limit, 0, sizeof limit);
	limit.BasicLimitInformation.LimitFlags =
	    JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	SetInformationJobObject(job, JobObjectExtendedLimitInformation,
	    &limit, sizeof limit);

	line[0] = L'\0';
	for (i = 2; i < argc; i++)
		quote(line, sizeof line / sizeof line[0], argv[i]);

	memset(&si, 0, sizeof si);
	si.cb = sizeof si;
	if (!CreateProcessW(NULL, line, NULL, NULL, TRUE, CREATE_SUSPENDED,
	    NULL, NULL, &si, &pi)) {
		fwprintf(stderr, L"run-job: cannot run %ls: %lu\n", argv[2],
		    GetLastError());
		return (127);
	}
	/* Assigned before it runs, so nothing it starts escapes the job. */
	if (!AssignProcessToJobObject(job, pi.hProcess)) {
		fwprintf(stderr, L"run-job: AssignProcessToJobObject: %lu\n",
		    GetLastError());
		TerminateProcess(pi.hProcess, 125);
		return (125);
	}
	ResumeThread(pi.hThread);
	CloseHandle(pi.hThread);

	if (WaitForSingleObject(pi.hProcess, ms) == WAIT_TIMEOUT)
		status = 124;
	else
		GetExitCodeProcess(pi.hProcess, &status);
	TerminateJobObject(job, status);
	CloseHandle(pi.hProcess);
	CloseHandle(job);
	return ((int)status);
}
