"""Clients on a real Windows console: control mode and plain attach.

Usage: win32-console.py tmux.exe [case ...]; run by control-client-console.sh.
A pipe does not go through the console proxy these cases are about.
"""

import ctypes
import os
import subprocess
import sys
import tempfile
import time
from ctypes import wintypes

from win32_conpty import PseudoConsole, check, kernel32

ENABLE_VIRTUAL_TERMINAL_INPUT = 0x200
PROCESS_SUSPEND_RESUME = 0x800

ntdll = ctypes.WinDLL("ntdll")
ntdll.NtSuspendProcess.argtypes = [wintypes.HANDLE]
ntdll.NtResumeProcess.argtypes = [wintypes.HANDLE]
kernel32.OpenProcess.restype = wintypes.HANDLE


def modes():
    """The console's input mode, output mode and code pages."""
    result = []
    for handle in (-10, -11):
        mode = wintypes.DWORD()
        check(kernel32.GetConsoleMode(kernel32.GetStdHandle(handle),
            ctypes.byref(mode)))
        result.append(mode.value)
    return result + [kernel32.GetConsoleCP(), kernel32.GetConsoleOutputCP()]


def raw_input():
    handle = kernel32.GetStdHandle(-10)
    check(kernel32.SetConsoleMode(handle, ENABLE_VIRTUAL_TERMINAL_INPUT))
    return handle


def keys(path):
    """In a pane: write each byte typed to path, in hex."""
    handle = raw_input()
    buf = ctypes.create_string_buffer(256)
    n = wintypes.DWORD()
    with open(path, "w", buffering=1) as f:
        f.write("ready ")
        f.flush()
        while kernel32.ReadFile(handle, buf, len(buf), n, None):
            f.write(buf.raw[:n.value].hex())
            f.flush()


def wrap(raw, path, *args):
    """On the console: run args and record the modes around them."""
    if raw == "raw":
        handle = raw_input()
        with open(path + ".ready", "w"):
            pass
        time.sleep(1)
    before = modes()
    status = subprocess.call(args)
    after = modes()
    typed = b""
    if raw == "raw":
        n = wintypes.DWORD()
        check(kernel32.GetNumberOfConsoleInputEvents(handle, ctypes.byref(n)))
        if n.value != 0:
            buf = ctypes.create_string_buffer(256)
            check(kernel32.ReadFile(handle, buf, len(buf), n, None))
            typed = buf.raw[:n.value]
    with open(path + ".tmp", "w") as f:
        f.write(repr((status, before == after, before, after, typed)))
    os.replace(path + ".tmp", path)


class Test:
    def __init__(self, tmux, name, directory):
        self.tmux = tmux
        self.directory = directory
        self.server = [tmux, "-Lconsole-%s-%d" % (name, os.getpid()),
            "-f/dev/null"]
        self.env = dict(os.environ)
        self.env.pop("TMUX", None)
        self.env["TERM"] = "xterm-256color"
        self.keys = os.path.join(directory, "keys")
        self.result = os.path.join(directory, "result")
        self.output = b""
        self.console = None
        self.run("new-session", "-d", "-x80", "-y24", sys.executable, "-B",
            os.path.abspath(__file__), "--keys", self.keys)
        self.wait(lambda: self.typed() is not None, "pane")

    def run(self, *args):
        return subprocess.run(self.server + list(args), env=self.env,
            check=True, capture_output=True, text=True, timeout=20
            ).stdout.strip()

    def typed(self):
        try:
            with open(self.keys) as f:
                data = f.read()
        except FileNotFoundError:
            return None
        return data[6:] if data.startswith("ready ") else None

    def start(self, *args, raw="line"):
        self.console = PseudoConsole(self.tmux, [sys.executable, "-B",
            os.path.abspath(__file__), "--wrap", raw, self.result] +
            self.server + list(args), self.env)

    def wait(self, condition, what):
        end = time.monotonic() + 10
        while not condition():
            if time.monotonic() >= end:
                raise AssertionError("timed out: %s; output %r" % (what,
                    self.output[-600:]))
            time.sleep(0.02)

    def expect(self, data, what):
        def found():
            self.output += self.console.take()
            return data in self.output
        self.wait(found, what)

    def finish(self):
        """The client has exited, leaving the console as it was."""
        text = []

        def read():
            # A scanner may hold a new file open.
            try:
                with open(self.result) as f:
                    text.append(f.read())
            except (FileNotFoundError, PermissionError):
                return False
            return True
        self.wait(read, "client exit")
        status, same, before, after, typed = eval(text[0])
        assert status == 0, ("status", status)
        assert same, ("console modes", before, after)
        return typed

    def control(self):
        self.start("-CC", "attach-session")
        self.expect(b"\033P1000p", "control mode")
        self.expect(b"%session-changed", "attach")

    def attach(self):
        self.start("attach-session")
        self.wait(lambda: self.run("list-clients") != "", "attach")

    def close(self):
        subprocess.run(self.server + ["kill-server"], env=self.env,
            capture_output=True, timeout=20)
        if self.console is not None:
            self.console.close()


def case_control_cr(test):
    test.control()
    for i in range(3):
        test.console.write(b"display-message -p 'cr'_%d\r" % i)
        test.expect(b"cr_%d" % i, "reply to CR")
    test.console.write(b"\r")
    test.expect(b"%exit", "empty line")
    test.finish()


def case_control_lf(test):
    test.control()
    for i in range(3):
        test.console.write(b"display-message -p 'lf'_%d\n" % i)
        test.expect(b"lf_%d" % i, "reply to LF")
    test.console.write(b"detach-client\n")
    test.expect(b"%exit", "detach")
    test.finish()


def case_control_line(test):
    """-C leaves the console its line mode, as a Unix tty, and reads it."""
    test.start("-C", "attach-session")
    test.expect(b"%session-changed", "attach")
    for i in range(3):
        test.console.write(b"display-message -p 'line'_%d\r" % i)
        test.expect(b"line_%d" % i, "reply to a line")
    test.console.write("display-message -p '\u00e9\U0001f600'_x\r".encode())
    test.expect("\u00e9\U0001f600_x".encode(), "reply to UTF-8")
    test.console.write(b"\003")
    time.sleep(0.5)
    test.console.write(b"display-message -p 'after'_c\r")
    test.expect(b"after_c", "reply after ^C")
    test.console.write(b"\004")
    test.expect(b"%exit", "^D")
    test.finish()


def case_control_line_empty(test):
    test.start("-C", "attach-session")
    test.expect(b"%session-changed", "attach")
    test.console.write(b"\r")
    test.expect(b"%exit", "empty line")
    test.finish()


def lingers(test, exited):
    time.sleep(1)
    assert not exited(), "wait-exit did not wait"


def wait_exit(test, *args):
    test.start(*args, "attach-session")
    test.expect(b"%session-changed", "attach")
    test.console.write(b"refresh-client -f wait-exit\r")
    test.wait(lambda: "wait-exit" in test.run("list-clients", "-F",
        "#{client_flags}"), "flag")
    test.run("detach-client", "-s", "0")
    test.expect(b"%exit", "detach")
    lingers(test, lambda: os.path.exists(test.result))
    test.console.write(b"a\r")
    lingers(test, lambda: os.path.exists(test.result))
    test.console.write(b"\r")
    test.finish()


def case_wait_exit_raw(test):
    wait_exit(test, "-CC")


def case_wait_exit_line(test):
    wait_exit(test, "-C")


def case_wait_exit_pipe(test):
    """wait-exit ends at an empty line, or at end of file."""
    for end in (b"b\n\n", None):
        client = subprocess.Popen(test.server + ["-C", "attach-session"],
            env=test.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        try:
            client.stdin.write(b"refresh-client -f wait-exit\n")
            client.stdin.flush()
            test.wait(lambda: "wait-exit" in test.run("list-clients", "-F",
                "#{client_flags}"), "flag")
            test.run("detach-client", "-s", "0")
            for line in client.stdout:
                if line.startswith(b"%exit"):
                    break
            lingers(test, lambda: client.poll() is not None)
            client.stdin.write(b"a\n")
            client.stdin.flush()
            lingers(test, lambda: client.poll() is not None)
            if end is None:
                client.stdin.close()
            else:
                client.stdin.write(end)
                client.stdin.flush()
            test.wait(lambda: client.poll() is not None, "client exit")
            assert client.returncode == 0, ("status", client.returncode)
        finally:
            client.kill()
            client.wait()


def case_attach_keys(test):
    test.attach()
    test.console.write(b"a\rb\nc\033[A")
    test.wait(lambda: test.typed() == "610d620a631b5b41", "keys")
    test.console.write(b"\033[200~x\ry\033[201~")
    test.wait(lambda: test.typed().endswith("780d79"), "paste")
    test.console.write(b"\002d")
    test.finish()


def case_attach_early(test):
    test.start("attach-session")
    test.console.write(b"early\r")
    test.wait(lambda: test.typed() == b"early\r".hex(), "early keys")
    test.console.write(b"\002d")
    test.finish()


def case_attach_replies(test):
    """No terminal reply reaches the pane, wherever a read splits them."""
    PseudoConsole.answer = lambda self, data: None
    for pad in range(0, 24, 3):
        test.output = b""
        test.start("attach-session")
        # The console asks DA1 itself first and takes one reply.
        test.expect(b"\033[c", "console's DA1 query")
        test.console.write(b"\033[?61c")
        test.output = test.output[test.output.index(b"\033[c") + 3:]
        test.expect(b"\033[>q", "XTVERSION query")
        test.expect(b"\033[c", "DA1 query")
        # tmux 3.8 asks DA1 first, later versions last.
        first = test.output.index(b"\033[c") < test.output.index(b"\033[>q")
        images = test.run("display-message", "-p", "#{image_support}") == "1"
        if images:
            test.expect(b"\033[14t", "size query")
        # Stop the client so that it reads the replies in full buffers.
        test.wait(lambda: test.run("list-clients") != "", "attach")
        client = kernel32.OpenProcess(PROCESS_SUSPEND_RESUME, False,
            int(test.run("list-clients", "-F", "#{client_pid}")))
        check(client)
        ntdll.NtSuspendProcess(client)
        da1 = b"\033[?1;2;4c"
        test.console.write((da1 if first else b"") +
            b"\033[>84;0;0c\033P>|test %s\033\\\033[?2026;2$y"
            b"\033]10;rgb:c8c8/c0c0/9393\033\\"
            b"\033]11;rgb:0505/0505/0505\033\\" % (b"x" * pad) +
            (b"" if first else da1) +
            (b"\033[8;24;80t\033[4;384;640t" if images else b""))
        time.sleep(0.2)
        ntdll.NtResumeProcess(client)
        kernel32.CloseHandle(client)
        time.sleep(0.5)
        assert test.typed() == "", ("reply typed", pad,
            bytes.fromhex(test.typed()))
        test.run("detach-client")
        test.finish()
        test.result += "+"
        test.console.close()


def case_raw_typeahead(test):
    """A command leaves what was typed for a parent that reads raw."""
    test.start("list-sessions", raw="raw")
    test.wait(lambda: os.path.exists(test.result + ".ready"), "wrapper")
    test.console.write(b"ahead\r")
    typed = test.finish()
    assert typed == b"ahead\r", ("typeahead", typed)


def main():
    tmux = os.path.abspath(sys.argv[1])
    cases = {name[5:]: function for name, function in globals().items()
        if name.startswith("case_")}
    failed = 0
    for name in sys.argv[2:] or cases:
        with tempfile.TemporaryDirectory(prefix="tmux-console-",
                ignore_cleanup_errors=True) as directory:
            test = Test(tmux, name, directory)
            try:
                cases[name](test)
                print(name + ": pass")
            except AssertionError as error:
                failed = 1
                print("%s: FAIL %s" % (name, error))
            finally:
                test.close()
    return failed


if sys.argv[1] == "--keys":
    keys(sys.argv[2])
elif sys.argv[1] == "--wrap":
    wrap(*sys.argv[2:])
else:
    sys.exit(main())
