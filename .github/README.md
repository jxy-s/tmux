# tmux for Windows

This fork builds [tmux](https://github.com/tmux/tmux) natively for Windows:
the same tmux, with the same commands, options and behavior, compiled with
clang-cl against the Windows SDK and running panes on ConPTY. It needs no
Cygwin, MSYS2 or WSL. Upstream does not take Windows support, so Windows
issues belong here, not in tmux/tmux.

## Installing

1. Download the zip for your machine (x64 or arm64) from the latest
   [release](https://github.com/jxy-s/tmux/releases).
2. Unzip it and keep `tmux.exe`, `conpty.dll` and `OpenConsole.exe`
   together in one directory.
3. Put that directory on `PATH` and check with `tmux -V`.

Requirements: Windows 10 (1809 or later) or Windows 11. Panes run `$SHELL`
when it is set, otherwise PowerShell 7, Windows PowerShell or `cmd.exe`, the
first one found.

## Using it over SSH

`tmux attach` over SSH reaches a server started on the desktop: each user
has one socket, whichever Windows session they log on to. A server started
over SSH instead runs in session 0, which has no visible desktop, so its
panes have no clipboard, mapped drives or network credentials, and
graphical programs never show.

To have sessions created over SSH run on your desktop, start a server there
when you log on and keep it running when its last session closes:

1. Add `set -g exit-empty off` to `~/.tmux.conf`.
2. Create a shortcut in the Startup folder (`shell:startup`) that runs
   `tmux.exe new -d`, minimized.

`tmux new` over SSH then asks that server for the session, so it runs on
your desktop, unelevated, as you. No service or administrator rights are
needed.

## Releases and branches

- Releases are named after the upstream release they build:
  `3.8-windows.1` is upstream 3.8 with the first build of the Windows port.
- `release-3.8`, `release-3.8a` and so on hold the source of each release,
  one branch per upstream tag.
- `windows` is the development branch. It is tested against upstream's
  master nightly and moves onto it weekly, or sooner when upstream tags a
  release; it is not a release.
- The Windows changes are a stack of patches kept on top of upstream by
  merging-rebase, as Git for Windows does: each update rebases the stack
  onto the new upstream above a merge of the old branch, so the branches
  only fast-forward and never need a force-pull. History keeps every
  earlier copy of the stack; the current patches are
  `$(win32/stack.sh base)..windows`, not `upstream/master..windows`.

## Building from source

From a Visual Studio developer prompt with LLVM's `clang-cl` and
[winflexbison](https://github.com/lexxmark/winflexbison) on `PATH`:

    cmake --preset x64-release
    cmake --build --preset x64-release

Use `arm64-release` on Arm. The binaries land in `build/<preset>`.

---

# Welcome to tmux!

tmux is a terminal multiplexer: it enables a number of terminals to be created,
accessed, and controlled from a single screen. tmux may be detached from a
screen and continue running in the background, then later reattached.

This release runs on OpenBSD, FreeBSD, NetBSD, Linux, macOS and Solaris.

## Dependencies

tmux depends on [libevent](https://libevent.org) 2.x, available from [this
page](https://github.com/libevent/libevent/releases/latest).

It also depends on [ncurses](https://www.gnu.org/software/ncurses/), available
from [this page](https://invisible-mirror.net/archives/ncurses/).

To build tmux, a C compiler (for example gcc or clang), make, pkg-config and a
suitable yacc (yacc or bison) are needed.

## Installation

### Binary packages

Some platforms provide binary packages for tmux, although these are sometimes
out of date. Examples are listed on
[this page](https://github.com/tmux/tmux/wiki/Installing).

### From release tarball

To build and install tmux from a release tarball, use:

~~~bash
./configure && make
sudo make install
~~~

tmux can use the utempter library to update utmp(5), if it is installed - run
configure with `--enable-utempter` to enable this.

For more detailed instructions on building and installing tmux, see
[this page](https://github.com/tmux/tmux/wiki/Installing).

### From version control

To get and build the latest from version control - note that this requires
`autoconf`, `automake` and `pkg-config`:

~~~bash
git clone https://github.com/tmux/tmux.git
cd tmux
sh autogen.sh
./configure && make
~~~

## Contributing

Bug reports, feature suggestions and especially code contributions are most
welcome. Please send by email to:

tmux-users@googlegroups.com

Or open a GitHub issue or pull request. **Please read [this
document](CONTRIBUTING.md) before opening an issue.**

There is [a list of suggestions for contributions](https://github.com/tmux/tmux/wiki/Contributing).
Please feel free to ask on the mailing list if you're thinking of working on something or need
further information.

## Documentation

For documentation on using tmux, see the tmux.1 manpage. View it from the
source tree with:

~~~bash
nroff -mdoc tmux.1|less
~~~

A small example configuration is in `example_tmux.conf`.

And a bash(1) completion file at:

https://github.com/scop/bash-completion/blob/main/completions-core/tmux.bash

For debugging, run tmux with `-v` or `-vv` to generate server and client log
files in the current directory.

## Support

The tmux mailing list for general discussion and bug reports is:

https://groups.google.com/forum/#!forum/tmux-users

Subscribe by sending an email to:

tmux-users+subscribe@googlegroups.com

## Merchandise

tmux merchandise is available from
[Commit Goods](https://commitgoods.com/collections/tmux?utm_source=github&utm_medium=referral) -
purchases help support the tmux project.
