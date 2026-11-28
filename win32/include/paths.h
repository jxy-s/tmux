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

#ifndef WIN32_PATHS_H
#define WIN32_PATHS_H

#define _PATH_BSHELL	win32_path_bshell()
#define _PATH_DEVNULL	"NUL"
#define _PATH_TMP	win32_path_tmp()
#define _PATH_TTY	"CONIN$"
#define _PATH_DEV	"\\\\.\\"
#define _PATH_DEFPATH	""
#define _PATH_VI	"vi"

const char	*win32_path_bshell(void);
const char	*win32_path_tmp(void);

#endif
