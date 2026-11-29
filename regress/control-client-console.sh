#!/bin/sh

# Windows only: a control mode client (-CC) on a console answers commands
# ending in CR and in LF, a plain client's keys and paste are passed on
# unchanged, and both leave the console's modes as they were.

[ -n "$WIN32_RUN_WINPYTHON" ] || exit 101

exec "$WIN32_RUN_WINPYTHON" -B win32-console.py "$(cygpath -m "$TEST_TMUX")"
