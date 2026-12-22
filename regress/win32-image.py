"""Run an image script's Python on Windows, with its clients on ConPTY.

The image tests attach clients to a Unix PTY through image_test.py. This
takes python3's place for them (win32-run.sh): it reads the program from
standard input as "python3 -B - args" would, after replacing the parts of
image_test.py that need a PTY. A client runs on the ConPTY beside tmux.exe
and this end answers the size queries a terminal would. The panes, which
echo typed images with cat on Unix, instead write what is appended to a file:
ConPTY's input parser swallows control strings, its output does not.
Everything else in the tests is upstream's.
"""

import ctypes
import os
import pathlib
import queue
import re
import shlex
import shutil
import sys
import tempfile
import threading
import time
import types
from ctypes import wintypes

from win32_conpty import PseudoConsole, check, kernel32

CAT = re.compile("stty raw -echo;(?: printf '\033]2;([A-Z0-9]+)\007';)?"
    " exec cat")


def set_raw(fd=0):
    """tty.setraw for this process's console."""
    check(kernel32.SetConsoleMode(kernel32.GetStdHandle(-10), 0x200))
    out = kernel32.GetStdHandle(-11)
    mode = wintypes.DWORD()
    check(kernel32.GetConsoleMode(out, ctypes.byref(mode)))
    # Processed output, VT sequences, and no return added to a line feed.
    check(kernel32.SetConsoleMode(out, mode.value | 0x1 | 0x4 | 0x8))
    check(kernel32.SetConsoleCP(65001))
    check(kernel32.SetConsoleOutputCP(65001))


def read_console(n=4096):
    data = ctypes.create_string_buffer(n)
    count = wintypes.DWORD()
    check(kernel32.ReadFile(kernel32.GetStdHandle(-10), data, n, count,
        None))
    return data.raw[:count.value]


def echo():
    while True:
        os.write(1, read_console())


def pane(directory, title=""):
    """Stands in for cat: echo keys, and what is appended to a file."""
    set_raw()
    threading.Thread(target=echo, daemon=True).start()
    # A respawned pane starts afresh, but nothing waits for one with no title,
    # which may have been written to already.
    mode = "w+b" if title else "a+b"
    with open(os.path.join(directory, os.environ["TMUX_PANE"]), mode,
            buffering=0) as f:
        f.seek(0)
        os.write(1, b"\033]2;" + title.encode() + b"\007")
        while os.path.exists(os.path.join(directory, "running")):
            data = f.read(4096)
            if data:
                view = memoryview(data)
                while view:
                    view = view[os.write(1, view):]
            else:
                time.sleep(0.005)


def pane_program(path, *args):
    """Run a test's own pane program, which reads the terminal raw."""
    typed = queue.SimpleQueue()

    def reader():
        while True:
            typed.put(read_console())

    def select(reads, writes, errors, timeout=None):
        end = time.monotonic() + timeout
        while typed.empty() and time.monotonic() < end:
            time.sleep(0.005)
        return ([] if typed.empty() else reads), [], []

    def setraw(fd):
        set_raw(fd)
        threading.Thread(target=reader, daemon=True).start()

    sys.modules["tty"] = types.SimpleNamespace(setraw=setraw)
    sys.modules["select"] = types.SimpleNamespace(select=select)
    os.read = lambda fd, n: typed.get()
    sys.argv = [path, *args]
    with open(path, encoding="utf-8") as f:
        source = f.read()
    exec(compile(source, path, "exec"), {"__name__": "__main__"})


def read_text(self, *args, **kwargs):
    """A file just renamed into place may still be open without sharing."""
    for _ in range(100):
        try:
            return upstream_read_text(self, *args, **kwargs)
        except PermissionError:
            time.sleep(0.02)
    return upstream_read_text(self, *args, **kwargs)


def run(self, *args, **kwargs):
    if args[:2] == ("pipe-pane", "-I"):
        # Input to the pane, past any prompt, as send already is.
        self.send(shlex.split(args[2])[2].encode())
        return ""
    if getattr(self, "directory", None) is None:
        self.directory = tempfile.mkdtemp(prefix="tmux-image-")
        open(os.path.join(self.directory, "running"), "w").close()
    command = " ".join(shlex.quote(arg.replace("\\", "/")) for arg in
        (sys.executable, "-B", os.path.abspath(__file__), "--pane",
        self.directory))
    args = [CAT.sub(lambda match: command + " " + (match[1] or ""), arg)
        for arg in args]
    return upstream_run(self, *args, **kwargs)


def send(self, data):
    pane = self.run("display-message", "-p", "#{pane_id}")
    with open(os.path.join(self.directory, pane), "ab") as f:
        f.write(data)


def read(self, duration=0.1):
    end = time.monotonic() + duration
    while True:
        data = self.fd.take()
        self.data.extend(data)
        if not data and self.fd.eof:
            raise RuntimeError("attached client exited")
        left = end - time.monotonic()
        if left <= 0:
            break
        time.sleep(min(left, 0.01))


def attach(self, graphical=True, utf8=True, cw=8, ch=16, term=None,
        kitty_graphics=False, reply_da=True, clear=True):
    if term is None:
        term = "xterm-256color" if graphical else "screen-256color"
    features = term + (":sixel" if graphical else ":sixel@")
    if kitty_graphics is not None:
        features += ":kittygraphics"
        if not kitty_graphics:
            features += "@"
    self.run("set-option", "-as", "terminal-features", features)
    env = dict(os.environ)
    env.pop("TMUX", None)
    env["TERM"] = term
    env["LC_ALL"] = "C.UTF-8" if utf8 else "C"
    console = PseudoConsole(self.server[0], self.server + (["-u"] if utf8 else []) +
        ["attach-session", "-t", "image"], env, self.sx, self.sy, cw, ch)
    client = image_test.Client(console.pid, console)
    self.clients.append(client)
    prefix = str(client.pid) + ":"
    self.wait(lambda: any(line.startswith(prefix) for line in
        self.run("list-clients", "-F", "#{client_pid}:").splitlines()))
    if reply_da:
        console.write(b"\033[?65;4c" if graphical else b"\033[?65c")
    self.wait(lambda: self.client_size(client) ==
        "%dx%d:%dx%d" % (self.sx, self.sy, cw, ch))
    if len(self.clients) == 1 and cw != 0 and ch != 0:
        self.wait(lambda: self.run("display-message", "-p",
            "#{window_cell_width}x#{window_cell_height}") ==
            "%dx%d" % (cw, ch))
    client.name = next(line.split(":", 1)[1] for line in
        self.run("list-clients", "-F",
            "#{client_pid}:#{client_name}").splitlines()
        if line.startswith(prefix))
    client.read(0.2)
    if clear:
        client.clear()
    return client


def resize(self, client, sx, sy, cw=8, ch=16):
    client.clear()
    if client.fd.size[:2] == (sx, sy):
        # A console reports no change of pixels alone; tmux asks for them
        # when the size changes.
        client.fd.resize(sx + 1, sy, cw, ch)
        self.wait(lambda: self.client_size(client) ==
            "%dx%d:%dx%d" % (sx + 1, sy, cw, ch))
        client.clear()
    client.fd.resize(sx, sy, cw, ch)
    self.wait(lambda: self.client_size(client) ==
        "%dx%d:%dx%d" % (sx, sy, cw, ch))
    self.wait(lambda: self.run("display-message", "-p",
        "#{window_width}x#{window_height}") == "%dx%d" % (sx, sy))
    client.read(0.2)


def close(self):
    self.run("kill-server", check=False)
    for client in self.clients:
        client.fd.close()
    os.unlink(os.path.join(self.directory, "running"))
    for _ in range(50):
        shutil.rmtree(self.directory, ignore_errors=True)
        if not os.path.exists(self.directory):
            break
        time.sleep(0.1)


if sys.argv[1:2] == ["--pane"]:
    pane(*sys.argv[2:])
    sys.exit(0)
if sys.argv[1] == "-B" and sys.argv[2] != "-":
    pane_program(*sys.argv[2:])
    sys.exit(0)

for name in ("fcntl", "termios"):
    sys.modules[name] = types.ModuleType(name)
os_write = os.write
os.write = lambda fd, data: fd.write(data) or len(data) \
    if isinstance(fd, PseudoConsole) else os_write(fd, data)
upstream_read_text = pathlib.Path.read_text
pathlib.Path.read_text = read_text
sys.path.insert(0, os.getcwd())
import image_test
image_test.Client.read = read
upstream_run = image_test.ImageTest.run
image_test.ImageTest.run = run
image_test.ImageTest.send = send
image_test.ImageTest.attach = attach
image_test.ImageTest.resize = resize
image_test.ImageTest.close = close

args = sys.argv[1:]
while args and args[0].startswith("-") and args[0] != "-":
    args.pop(0)
if args[:1] != ["-"]:
    sys.exit("win32-image.py: expected the program on standard input")
sys.argv = args
source = sys.stdin.buffer.read().decode()
exec(compile(source, "<stdin>", "exec"), {"__name__": "__main__"})
