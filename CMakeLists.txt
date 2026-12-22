# Native Windows build (clang-cl, Ninja). Unix builds use autotools.

cmake_minimum_required(VERSION 3.25)

if(NOT WIN32)
	message(FATAL_ERROR "CMake builds native Windows tmux only; use autotools elsewhere")
endif()

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(tmux LANGUAGES C)

# tmux relies on C that MSVC's cl lacks (VLAs, forward-declared static arrays).
if(NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_C_SIMULATE_ID STREQUAL "MSVC")
	message(FATAL_ERROR "build with clang-cl (LLVM); MSVC cl is not supported")
endif()

# Version and sources come from the autotools files so that upstream changes
# build without edits here.
file(READ "${CMAKE_SOURCE_DIR}/configure.ac" _configure_ac)
string(REGEX MATCH "AC_INIT\\(\\[tmux\\], *([^)]+)\\)" _ "${_configure_ac}")
set(TMUX_VERSION "${CMAKE_MATCH_1}")

file(READ "${CMAKE_SOURCE_DIR}/Makefile.am" _makefile_am)
string(REGEX MATCH "\ndist_tmux_SOURCES = ([^\n]*\\\\\n)*[^\n]*\n" _block "${_makefile_am}")
string(REGEX REPLACE "^\ndist_tmux_SOURCES = " "" _block "${_block}")
string(REGEX REPLACE "[\\\\\n\t ]+" ";" _block "${_block}")
set(TMUX_SOURCES)
foreach(_f IN LISTS _block)
	if(_f MATCHES "\\.c$")
		list(APPEND TMUX_SOURCES "${_f}")
	elseif(_f MATCHES "\\.y$")
		set(TMUX_YACC "${_f}")
	endif()
endforeach()
if(NOT TMUX_SOURCES OR NOT TMUX_YACC)
	message(FATAL_ERROR "could not read dist_tmux_SOURCES from Makefile.am")
endif()

# configure's --enable-images, on by default here.
option(TMUX_IMAGES "Build with image support (kitty graphics and sixel)" ON)
if(TMUX_IMAGES)
	string(REGEX MATCH "\nif ENABLE_IMAGES\ndist_tmux_SOURCES \\+= ([^\n]*\\\\\n)*[^\n]*\n"
		_block "${_makefile_am}")
	string(REGEX MATCHALL "[a-z0-9-]+\\.c" _block "${_block}")
	if(NOT _block)
		message(FATAL_ERROR "could not read the image sources from Makefile.am")
	endif()
	list(APPEND TMUX_SOURCES ${_block})
endif()

find_program(BISON_EXECUTABLE NAMES win_bison bison yacc REQUIRED)
# winflexbison finds its data directory beside the real executable, not
# beside a WinGet link to it.
file(REAL_PATH "${BISON_EXECUTABLE}" BISON_EXECUTABLE)
string(REGEX REPLACE "\\.y$" ".c" _yacc_c "${TMUX_YACC}")
add_custom_command(
	OUTPUT "${CMAKE_BINARY_DIR}/${_yacc_c}"
	COMMAND "${BISON_EXECUTABLE}" -y -o "${CMAKE_BINARY_DIR}/${_yacc_c}"
		"${CMAKE_SOURCE_DIR}/${TMUX_YACC}"
	DEPENDS "${CMAKE_SOURCE_DIR}/${TMUX_YACC}"
	VERBATIM)
list(APPEND TMUX_SOURCES "${CMAKE_BINARY_DIR}/${_yacc_c}")

# The compat replacements configure would pick for a system without them.
set(TMUX_COMPAT_SOURCES
	compat/asprintf.c
	compat/base64.c
	compat/err.c
	compat/explicit_bzero.c
	compat/freezero.c
	compat/getline.c
	compat/getopt_long.c
	compat/getprogname.c
	compat/imsg-buffer.c
	compat/imsg.c
	compat/memmem.c
	compat/reallocarray.c
	compat/recallocarray.c
	compat/setproctitle.c
	compat/strcasestr.c
	compat/strlcat.c
	compat/strlcpy.c
	compat/strndup.c
	compat/strsep.c
	compat/strtonum.c
	compat/unvis.c
	compat/utf8proc.c
	compat/vis.c
)

include(FetchContent)

set(EVENT__LIBRARY_TYPE STATIC CACHE STRING "" FORCE)
set(EVENT__MSVC_STATIC_RUNTIME ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_OPENSSL ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_MBEDTLS ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_TESTS ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_REGRESS ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_SAMPLES ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_BENCHMARK ON CACHE BOOL "" FORCE)
set(EVENT__DISABLE_DEBUG_MODE ON CACHE BOOL "" FORCE)
FetchContent_Declare(libevent
	URL https://github.com/libevent/libevent/releases/download/release-2.1.12-stable/libevent-2.1.12-stable.tar.gz
	URL_HASH SHA256=92e6de1be9ec176428fd2367677e61ceffc2ee1cb119035037a27d346b0403bb
	DOWNLOAD_EXTRACT_TIMESTAMP TRUE
	EXCLUDE_FROM_ALL)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
FetchContent_MakeAvailable(libevent)
unset(CMAKE_POLICY_VERSION_MINIMUM)

# utf8proc for character widths and UTF-8 conversion: the CRT's wchar_t is
# 16 bits and cannot hold code points above U+FFFF.
set(UTF8PROC_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(utf8proc
	URL https://github.com/JuliaStrings/utf8proc/archive/refs/tags/v2.11.2.tar.gz
	URL_HASH SHA256=a9b8d8fd57fb3aeca2aede62fd58958036d3bd29871afc1b871e3916c48420a7
	DOWNLOAD_EXTRACT_TIMESTAMP TRUE
	EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(utf8proc)

# TRE for POSIX regex. It has no CMake build: populate only, then build the
# library sources listed in its lib/Makefile.am.
FetchContent_Declare(tre
	URL https://github.com/laurikari/tre/archive/refs/tags/v0.9.0.tar.gz
	URL_HASH SHA256=5b7e5a730f041c6b0dab8f66576cda917577ec06bb393f156b169c51bca170d1
	DOWNLOAD_EXTRACT_TIMESTAMP TRUE
	SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(tre)
# Microsoft's ConPTY (conpty.dll and OpenConsole.exe, from Windows
# Terminal). Placed beside tmux.exe, it is used instead of the system's
# (win32-pty.c): the system's re-renders pane output, while this one passes
# it through. The package is a zip; nothing in it is built.
FetchContent_Declare(conpty
	URL https://api.nuget.org/v3-flatcontainer/microsoft.windows.console.conpty/1.25.261109001/microsoft.windows.console.conpty.1.25.261109001.nupkg
	URL_HASH SHA256=3d77f535df848e44225c2a8912ac844fecb23f3057732b639f3034b587496f09
	DOWNLOAD_NAME conpty.zip
	DOWNLOAD_EXTRACT_TIMESTAMP TRUE
	SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(conpty)
if(CMAKE_C_COMPILER_TARGET MATCHES "^aarch64")
	set(CONPTY_ARCH arm64)
elseif(CMAKE_C_COMPILER_TARGET MATCHES "^i[3-6]86")
	set(CONPTY_ARCH x86)
else()
	set(CONPTY_ARCH x64)
endif()
set(CONPTY_FILES
	"${conpty_SOURCE_DIR}/runtimes/win-${CONPTY_ARCH}/native/conpty.dll"
	"${conpty_SOURCE_DIR}/build/native/runtimes/${CONPTY_ARCH}/OpenConsole.exe")

configure_file("${CMAKE_SOURCE_DIR}/win32/tre/tre-config.h"
	"${tre_SOURCE_DIR}/local_includes/tre-config.h" COPYONLY)
add_library(tre STATIC
	${tre_SOURCE_DIR}/lib/regcomp.c
	${tre_SOURCE_DIR}/lib/regerror.c
	${tre_SOURCE_DIR}/lib/regexec.c
	${tre_SOURCE_DIR}/lib/tre-ast.c
	${tre_SOURCE_DIR}/lib/tre-compile.c
	${tre_SOURCE_DIR}/lib/tre-match-backtrack.c
	${tre_SOURCE_DIR}/lib/tre-match-parallel.c
	${tre_SOURCE_DIR}/lib/tre-mem.c
	${tre_SOURCE_DIR}/lib/tre-parse.c
	${tre_SOURCE_DIR}/lib/tre-stack.c)
target_include_directories(tre PRIVATE "${CMAKE_SOURCE_DIR}/win32/tre")
target_include_directories(tre PUBLIC "${tre_SOURCE_DIR}/local_includes")
target_compile_definitions(tre PRIVATE HAVE_CONFIG_H _CRT_SECURE_NO_WARNINGS)

# zlib and libpng for images. Their own CMake builds add shared libraries,
# tests and install rules: populate only, then build the library sources.
# libpng goes without its Neon and SSE code: it decodes untrusted images, and
# plain C is fast enough.
if(TMUX_IMAGES)
	FetchContent_Declare(zlib
		URL https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz
		URL_HASH SHA256=02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584
		DOWNLOAD_EXTRACT_TIMESTAMP TRUE
		SOURCE_SUBDIR no-cmake)
	FetchContent_Declare(libpng
		URL https://github.com/pnggroup/libpng/archive/refs/tags/v1.6.59.tar.gz
		URL_HASH SHA256=2540302a1844ad2b2b501977abecfa850f265f97b78f065a712ab4074a89f5b5
		DOWNLOAD_EXTRACT_TIMESTAMP TRUE
		SOURCE_SUBDIR no-cmake)
	FetchContent_MakeAvailable(zlib libpng)
	add_library(zlib STATIC
		${zlib_SOURCE_DIR}/adler32.c
		${zlib_SOURCE_DIR}/compress.c
		${zlib_SOURCE_DIR}/crc32.c
		${zlib_SOURCE_DIR}/deflate.c
		${zlib_SOURCE_DIR}/inffast.c
		${zlib_SOURCE_DIR}/inflate.c
		${zlib_SOURCE_DIR}/inftrees.c
		${zlib_SOURCE_DIR}/trees.c
		${zlib_SOURCE_DIR}/uncompr.c
		${zlib_SOURCE_DIR}/zutil.c)
	target_include_directories(zlib PUBLIC "${zlib_SOURCE_DIR}")
	configure_file("${libpng_SOURCE_DIR}/scripts/pnglibconf.h.prebuilt"
		"${CMAKE_BINARY_DIR}/libpng/pnglibconf.h" COPYONLY)
	add_library(png STATIC
		${libpng_SOURCE_DIR}/png.c
		${libpng_SOURCE_DIR}/pngerror.c
		${libpng_SOURCE_DIR}/pngget.c
		${libpng_SOURCE_DIR}/pngmem.c
		${libpng_SOURCE_DIR}/pngpread.c
		${libpng_SOURCE_DIR}/pngread.c
		${libpng_SOURCE_DIR}/pngrio.c
		${libpng_SOURCE_DIR}/pngrtran.c
		${libpng_SOURCE_DIR}/pngrutil.c
		${libpng_SOURCE_DIR}/pngset.c
		${libpng_SOURCE_DIR}/pngtrans.c
		${libpng_SOURCE_DIR}/pngwio.c
		${libpng_SOURCE_DIR}/pngwrite.c
		${libpng_SOURCE_DIR}/pngwtran.c
		${libpng_SOURCE_DIR}/pngwutil.c)
	target_include_directories(png PUBLIC
		"${libpng_SOURCE_DIR}"
		"${CMAKE_BINARY_DIR}/libpng")
	target_compile_definitions(png PRIVATE
		PNG_ARM_NEON_OPT=0
		PNG_INTEL_SSE_OPT=0
		_CRT_SECURE_NO_WARNINGS)
	target_link_libraries(png PUBLIC zlib)
	set(TMUX_IMAGE_LIBS png zlib)
endif()

foreach(_dep event_core_static utf8proc tre ${TMUX_IMAGE_LIBS})
	target_compile_options(${_dep} PRIVATE -w)
endforeach()

add_executable(tmux
	${TMUX_SOURCES}
	${TMUX_COMPAT_SOURCES}
	win32/osdep-win32.c
	win32/win32-compat.c
	win32/win32-daemon.c
	win32/win32-error.c
	win32/win32-event.c
	win32/win32-fd.c
	win32/win32-fdpass.c
	win32/win32-glob.c
	win32/win32-path.c
	win32/win32-process.c
	win32/win32-pty.c
	win32/win32-signal.c
	win32/win32-socket.c
	win32/win32-terminfo.c
	win32/win32-tty.c
	win32/win32-user.c
)

target_include_directories(tmux PRIVATE
	"${CMAKE_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/win32/include"
	"${libevent_SOURCE_DIR}/include"
	"${libevent_BINARY_DIR}/include"
)

target_compile_definitions(tmux PRIVATE
	TMUX_VERSION="${TMUX_VERSION}"
	TMUX_CONF="~/.tmux.conf:$XDG_CONFIG_HOME/tmux/tmux.conf:~/.config/tmux/tmux.conf"
	TMUX_SOCK="$TMUX_TMPDIR:$LOCALAPPDATA"
	TMUX_LOCK_CMD="lock -np"
	TMUX_MOUSE=1
	HAVE_EVENT2_EVENT_H
	HAVE_UTF8PROC
	UTF8PROC_STATIC
	HAVE_CURSES_H
	HAVE_TIPARM
	HAVE_TIPARM_S
	HAVE_STDINT_H
	HAVE_STRNLEN
	HAVE_HTONLL
	HAVE_NTOHLL
	$<$<CONFIG:Debug>:DEBUG>
	$<$<BOOL:${TMUX_IMAGES}>:ENABLE_IMAGES>
	$<$<BOOL:${TMUX_IMAGES}>:HAVE_LIBPNG>
)

target_compile_options(tmux PRIVATE
	/FI${CMAKE_SOURCE_DIR}/win32/win32-platform.h
	/utf-8
	/W3
	# Callbacks take int where libevent's evutil_socket_t is intptr_t; the
	# fd model keeps every socket value within int.
	-Wno-incompatible-function-pointer-types
	-Wno-pointer-sign
	-Wno-sign-compare
	-Wno-unused-parameter
	-Wno-deprecated-declarations
)

target_link_options(tmux PRIVATE
	/MANIFEST:EMBED
	/MANIFESTINPUT:${CMAKE_SOURCE_DIR}/win32/tmux.manifest)
set_property(TARGET tmux APPEND PROPERTY LINK_DEPENDS
	${CMAKE_SOURCE_DIR}/win32/tmux.manifest)
add_custom_command(TARGET tmux POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CONPTY_FILES}
	    $<TARGET_FILE_DIR:tmux>
	VERBATIM)
install(TARGETS tmux RUNTIME DESTINATION bin)
install(FILES ${CONPTY_FILES} DESTINATION bin)

target_link_libraries(tmux PRIVATE
	event_core_static
	utf8proc
	tre
	${TMUX_IMAGE_LIBS}
	ws2_32
	advapi32
	userenv
	ntdll
)

add_executable(regex-check EXCLUDE_FROM_ALL win32/test/regex-check.c)
target_include_directories(regex-check PRIVATE "${CMAKE_SOURCE_DIR}/win32/include")
target_link_libraries(regex-check PRIVATE tre)

add_executable(terminfo-check EXCLUDE_FROM_ALL
	win32/test/terminfo-check.c
	win32/win32-terminfo.c)
target_include_directories(terminfo-check PRIVATE
	$<TARGET_PROPERTY:tmux,INCLUDE_DIRECTORIES>)
target_compile_options(terminfo-check PRIVATE
	/FI${CMAKE_SOURCE_DIR}/win32/win32-platform.h)
target_link_libraries(terminfo-check PRIVATE ws2_32)

add_executable(uid-check EXCLUDE_FROM_ALL
	win32/test/uid-check.c
	win32/win32-user.c
	xmalloc.c
	compat/asprintf.c
	compat/reallocarray.c
	compat/recallocarray.c
	compat/strlcpy.c
	compat/strndup.c)
target_include_directories(uid-check PRIVATE
	$<TARGET_PROPERTY:tmux,INCLUDE_DIRECTORIES>)
target_compile_options(uid-check PRIVATE
	/FI${CMAKE_SOURCE_DIR}/win32/win32-platform.h)
target_link_libraries(uid-check PRIVATE advapi32 userenv)

# For regress/win32-run.sh: runs each script in a job object, and runs an
# MSYS2 python3 from a native parent.
add_executable(run-job win32/test/run-job.c)
add_executable(exec-native win32/test/exec-native.c)

file(WRITE "${CMAKE_BINARY_DIR}/.gitignore" "*\n")
