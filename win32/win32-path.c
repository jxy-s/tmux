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
 * Paths. tmux on Windows works with native paths using forward slashes
 * (C:/Users/...). A path with one leading slash has no meaning to Windows
 * beyond "on the current drive", so it is read the way Git for Windows'
 * MSYS runtime reads it, as Git Bash users and scripts write paths:
 * /dev/null is NUL, /tmp is the user's temporary directory, /c/... is
 * C:/..., and anything else is under the Git for Windows root.
 */

#include <sys/types.h>

#include <ctype.h>
#include <string.h>
#include <userenv.h>

#include "tmux.h"
#include "win32.h"

/* Git for Windows' install directory, with forward slashes. */
const char *
win32_git_root(void)
{
	static char	 root[MAX_PATH];
	static int	 done;
	char		 git[MAX_PATH], *cp;
	DWORD		 size = sizeof root, type;
	HKEY		 key;
	const char	*subdirs[] = { "/cmd", "/bin", "/mingw64/bin",
			    "/clangarm64/bin" }, *path;
	u_int		 i;
	size_t		 len, sublen;

	if (done)
		return (*root == '\0' ? NULL : root);
	done = 1;

	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\GitForWindows", 0,
	    KEY_READ, &key) == ERROR_SUCCESS) {
		if (RegQueryValueExA(key, "InstallPath", NULL, &type,
		    (BYTE *)root, &size) != ERROR_SUCCESS || type != REG_SZ)
			*root = '\0';
		RegCloseKey(key);
	}
	/* Only PATH: with no path SearchPath also tries the current directory. */
	if (*root == '\0' && (path = getenv("PATH")) != NULL &&
	    SearchPathA(path, "git.exe", NULL, sizeof git, git, NULL) != 0) {
		win32_slashes(git);
		if ((cp = strrchr(git, '/')) != NULL)
			*cp = '\0';
		len = strlen(git);
		for (i = 0; i < nitems(subdirs); i++) {
			sublen = strlen(subdirs[i]);
			if (len > sublen &&
			    strcasecmp(git + len - sublen, subdirs[i]) == 0) {
				git[len - sublen] = '\0';
				strlcpy(root, git, sizeof root);
				break;
			}
		}
	}
	win32_slashes(root);
	len = strlen(root);
	if (len > 0 && root[len - 1] == '/')
		root[len - 1] = '\0';
	return (*root == '\0' ? NULL : root);
}

/*
 * The user's profile directory (the passwd home), with forward slashes,
 * found without the environment; NULL if it cannot be found.
 */
const char *
win32_profile_dir(void)
{
	static char	 dir[MAX_PATH];
	wchar_t		 path[MAX_PATH];
	DWORD		 size = MAX_PATH;
	HANDLE		 token;

	if (*dir != '\0')
		return (dir);
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
		return (NULL);
	if (!GetUserProfileDirectoryW(token, path, &size) ||
	    WideCharToMultiByte(CP_UTF8, 0, path, -1, dir, sizeof dir, NULL,
	    NULL) == 0)
		*dir = '\0';
	CloseHandle(token);
	if (*dir == '\0')
		return (NULL);
	win32_slashes(dir);
	return (dir);
}

/*
 * The user's temporary directory (MSYS /tmp), without a trailing slash:
 * the profile's AppData/Local/Temp, found without the environment, as
 * callers (regress scripts) may point TMP or TEMP at a file.
 */
const char *
win32_temp_dir(void)
{
	static char	 dir[MAX_PATH];
	const char	*profile;

	if (*dir != '\0')
		return (dir);
	if ((profile = win32_profile_dir()) != NULL)
		snprintf(dir, sizeof dir, "%s/AppData/Local/Temp", profile);
	if (*dir == '\0') {
		GetWindowsDirectoryA(dir, sizeof dir - 8);
		strlcat(dir, "/Temp", sizeof dir);
	}
	win32_slashes(dir);
	return (dir);
}

/* The directory relative paths resolve against, once the process left it. */
static char	path_cwd[PATH_MAX];

/* Keep the current directory as the base for relative paths. */
void
win32_path_keep_cwd(void)
{
	if (_getcwd(path_cwd, sizeof path_cwd) == NULL)
		*path_cwd = '\0';
	win32_slashes(path_cwd);
}

/* The kept directory, or NULL. */
const char *
win32_path_cwd(void)
{
	if (*path_cwd == '\0')
		return (NULL);
	return (path_cwd);
}

/* Does this component of an MSYS path end here? */
static int
path_end(char c)
{
	return (c == '\0' || c == '/');
}

/*
 * The native path for a path tmux was given. Returns the input unchanged
 * or a translation in buf.
 */
const char *
win32_path(const char *path, char *buf, size_t size)
{
	const char	*root;

	if (path == NULL)
		return (path);
	if (*path_cwd != '\0' && path[0] != '\0' && path[0] != '/' &&
	    path[0] != '\\' && !(isalpha((u_char)path[0]) && path[1] == ':')) {
		snprintf(buf, size, "%s/%s", path_cwd, path);
		return (buf);
	}
	if (path[0] != '/' || path[1] == '/')
		return (path);
	if (strcmp(path, "/dev/null") == 0)
		return ("NUL");
	if (strncmp(path, "/tmp", 4) == 0 && path_end(path[4])) {
		snprintf(buf, size, "%s%s", win32_temp_dir(), path + 4);
		return (buf);
	}
	if (isalpha((u_char)path[1]) && path_end(path[2])) {
		snprintf(buf, size, "%c:/%s", toupper((u_char)path[1]),
		    path[2] == '\0' ? "" : path + 3);
		return (buf);
	}
	if ((root = win32_git_root()) == NULL)
		return (path);
	/* MSYS mounts usr/bin on /bin. */
	if (strncmp(path, "/bin", 4) == 0 && path_end(path[4])) {
		snprintf(buf, size, "%s/usr/bin%s", root, path + 4);
		return (buf);
	}
	snprintf(buf, size, "%s%s", root, path);
	return (buf);
}

/* Does path start with directory dir (either case)? */
static const char *
path_under(const char *path, const char *dir)
{
	size_t	len = strlen(dir);

	if (len == 0 || strncasecmp(path, dir, len) != 0 || !path_end(path[len]))
		return (NULL);
	return (path + len);
}

/*
 * The MSYS form of a native path, as the MSYS programs in panes see it:
 * the temporary directory is /tmp, the Git installation is /, a drive is
 * /c. The inverse of win32_path. Returns the input unchanged or the result
 * in buf.
 */
const char *
win32_path_msys(const char *path, char *buf, size_t size)
{
	char		 copy[PATH_MAX];
	const char	*rest, *root;

	if (strlcpy(copy, path, sizeof copy) >= sizeof copy)
		return (path);
	win32_slashes(copy);
	if ((rest = path_under(copy, win32_temp_dir())) != NULL) {
		snprintf(buf, size, "/tmp%s", rest);
		return (buf);
	}
	if ((root = win32_git_root()) != NULL &&
	    (rest = path_under(copy, root)) != NULL) {
		snprintf(buf, size, "%s", *rest == '\0' ? "/" : rest);
		return (buf);
	}
	if (isalpha((u_char)copy[0]) && copy[1] == ':' &&
	    path_end(copy[2])) {
		snprintf(buf, size, "/%c%s", tolower((u_char)copy[0]),
		    copy + 2);
		return (buf);
	}
	return (path);
}
