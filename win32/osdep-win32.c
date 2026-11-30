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
 * There is no foreground process group (tcgetpgrp) on Windows. A pane's
 * processes are in its job object; the newest one still running stands in
 * for the foreground process.
 */

#include <sys/types.h>

#include <event.h>
#include <string.h>

#include "tmux.h"
#include "win32.h"

static HANDLE
osdep_foreground(int fd, DWORD access)
{
	JOBOBJECT_BASIC_PROCESS_ID_LIST	*list;
	HANDLE				 job, h = NULL;
	DWORD				 size, code;
	BOOL				 member;
	int				 i;

	if ((job = win32_pty_job(fd)) == NULL)
		return (NULL);
	size = sizeof *list + 255 * sizeof list->ProcessIdList[0];
	list = xmalloc(size);
	if (!QueryInformationJobObject(job, JobObjectBasicProcessIdList, list,
	    size, NULL) && GetLastError() != ERROR_MORE_DATA) {
		free(list);
		return (NULL);
	}
	for (i = (int)list->NumberOfProcessIdsInList - 1; i >= 0; i--) {
		h = OpenProcess(access, FALSE, (DWORD)list->ProcessIdList[i]);
		if (h == NULL)
			continue;
		/* The pid may have been reused since the list was taken. */
		if (GetExitCodeProcess(h, &code) && code == STILL_ACTIVE &&
		    IsProcessInJob(h, job, &member) && member)
			break;
		CloseHandle(h);
		h = NULL;
	}
	free(list);
	return (h);
}

char *
osdep_get_name(int fd, __unused char *tty)
{
	HANDLE	 h;
	wchar_t	 path[MAX_PATH], *base, *dot;
	DWORD	 size = MAX_PATH;
	char	*name;
	int	 n;

	if ((h = osdep_foreground(fd, PROCESS_QUERY_LIMITED_INFORMATION)) ==
	    NULL)
		return (NULL);
	if (!QueryFullProcessImageNameW(h, 0, path, &size)) {
		CloseHandle(h);
		return (NULL);
	}
	CloseHandle(h);
	base = wcsrchr(path, L'\\');
	base = (base == NULL) ? path : base + 1;
	if ((dot = wcsrchr(base, L'.')) != NULL && _wcsicmp(dot, L".exe") == 0)
		*dot = L'\0';
	n = WideCharToMultiByte(CP_UTF8, 0, base, -1, NULL, 0, NULL, NULL);
	name = xmalloc(n);
	WideCharToMultiByte(CP_UTF8, 0, base, -1, name, n, NULL, NULL);
	return (name);
}

/*
 * The current directory lives in the process parameters in the PEB. The
 * offsets are those of the 64-bit layout (arm64 and x64, including x64
 * emulated on arm64); a 32-bit process gets no answer. winternl.h needs
 * macros win32-platform.h removes, so the one structure is declared here.
 */
struct osdep_basic_information {
	LONG		 exit_status;
	void		*peb;
	ULONG_PTR	 affinity;
	LONG		 priority;
	ULONG_PTR	 pid;
	ULONG_PTR	 ppid;
};
char *
osdep_get_cwd(int fd)
{
	static char			 cwd[MAX_PATH * 3];
	LONG				(NTAPI *query)(HANDLE, int, void *,
					    ULONG, ULONG *);
	struct osdep_basic_information	 pbi;
	HANDLE				 h;
	BOOL				 wow64 = FALSE;
	uintptr_t			 params;
	struct {
		USHORT		length;
		USHORT		maximum;
		ULONG		pad;
		uintptr_t	buffer;
	}				 dir;
	wchar_t				 path[MAX_PATH + 1];
	size_t				 len;
	char				*result = NULL;
	static char			 msys[MAX_PATH * 3];
	char				 image[MAX_PATH * 3];
	DWORD				 size;

	query = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"),
	    "NtQueryInformationProcess");
	if (query == NULL)
		return (NULL);
	h = osdep_foreground(fd,
	    PROCESS_QUERY_INFORMATION|PROCESS_VM_READ);
	if (h == NULL)
		return (NULL);
	if (IsWow64Process(h, &wow64) && wow64)
		goto out;
	if (query(h, 0, &pbi, sizeof pbi, NULL) != 0)
		goto out;
	if (!ReadProcessMemory(h, (char *)pbi.peb + 0x20, &params,
	    sizeof params, NULL))
		goto out;
	if (!ReadProcessMemory(h, (void *)(params + 0x38), &dir, sizeof dir,
	    NULL))
		goto out;
	len = dir.length / sizeof path[0];
	if (len == 0 || len > MAX_PATH)
		goto out;
	if (!ReadProcessMemory(h, (void *)dir.buffer, path,
	    len * sizeof path[0], NULL))
		goto out;
	/* Drop the trailing backslash, but not from a drive's root. */
	if (len > 3 && path[len - 1] == L'\\')
		len--;
	path[len] = L'\0';
	if (WideCharToMultiByte(CP_UTF8, 0, path, -1, cwd, sizeof cwd, NULL,
	    NULL) == 0)
		goto out;
	win32_slashes(cwd);
	result = cwd;

	/* An MSYS program's directory in its own form, as its pwd shows. */
	size = sizeof image;
	if (QueryFullProcessImageNameA(h, 0, image, &size) &&
	    win32_is_cygwin_program(image))
		result = (char *)win32_path_msys(cwd, msys, sizeof msys);
out:
	CloseHandle(h);
	return (result);
}

struct event_base *
osdep_event_init(void)
{
	return (event_init());
}
