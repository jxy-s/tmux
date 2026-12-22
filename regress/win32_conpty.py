"""A native program on a real Windows console, for the regress scripts.

PseudoConsole runs a program on the ConPTY beside tmux.exe and is the
terminal's end of it. The Python must be a Windows one, of tmux.exe's
architecture.
"""

import ctypes
import os
import re
import subprocess
import threading
from ctypes import wintypes

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

ATTRIBUTE_PSEUDOCONSOLE = 0x20016
EXTENDED_STARTUPINFO_PRESENT = 0x80000
CREATE_UNICODE_ENVIRONMENT = 0x400
STARTF_USESTDHANDLES = 0x100


class STARTUPINFO(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("lpReserved", wintypes.LPWSTR),
        ("lpDesktop", wintypes.LPWSTR), ("lpTitle", wintypes.LPWSTR),
        ("dwX", wintypes.DWORD), ("dwY", wintypes.DWORD),
        ("dwXSize", wintypes.DWORD), ("dwYSize", wintypes.DWORD),
        ("dwXCountChars", wintypes.DWORD), ("dwYCountChars", wintypes.DWORD),
        ("dwFillAttribute", wintypes.DWORD), ("dwFlags", wintypes.DWORD),
        ("wShowWindow", wintypes.WORD), ("cbReserved2", wintypes.WORD),
        ("lpReserved2", ctypes.c_void_p), ("hStdInput", wintypes.HANDLE),
        ("hStdOutput", wintypes.HANDLE), ("hStdError", wintypes.HANDLE),
        ("lpAttributeList", ctypes.c_void_p)]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [("hProcess", wintypes.HANDLE), ("hThread", wintypes.HANDLE),
        ("dwProcessId", wintypes.DWORD), ("dwThreadId", wintypes.DWORD)]


kernel32.GetStdHandle.restype = wintypes.HANDLE
kernel32.GetConsoleMode.argtypes = [wintypes.HANDLE,
    ctypes.POINTER(wintypes.DWORD)]
kernel32.SetConsoleMode.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.CreateProcessW.argtypes = [wintypes.LPCWSTR, wintypes.LPWSTR,
    ctypes.c_void_p, ctypes.c_void_p, wintypes.BOOL, wintypes.DWORD,
    ctypes.c_void_p, wintypes.LPCWSTR, ctypes.c_void_p, ctypes.c_void_p]
kernel32.CreatePipe.argtypes = [ctypes.POINTER(wintypes.HANDLE),
    ctypes.POINTER(wintypes.HANDLE), ctypes.c_void_p, wintypes.DWORD]
kernel32.ReadFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p,
    wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p]
kernel32.WriteFile.argtypes = kernel32.ReadFile.argtypes
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.InitializeProcThreadAttributeList.argtypes = [ctypes.c_void_p,
    wintypes.DWORD, wintypes.DWORD, ctypes.POINTER(ctypes.c_size_t)]
kernel32.UpdateProcThreadAttribute.argtypes = [ctypes.c_void_p,
    wintypes.DWORD, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t,
    ctypes.c_void_p, ctypes.c_void_p]


def check(ok):
    if not ok:
        raise ctypes.WinError(ctypes.get_last_error())


class PseudoConsole:
    """A program on the ConPTY beside tmux, and the terminal's end."""

    def __init__(self, tmux, args, env, sx=80, sy=24, cw=8, ch=16):
        self.lib = ctypes.WinDLL(os.path.join(os.path.dirname(tmux),
            "conpty.dll"))
        self.lib.ConptyCreatePseudoConsole.argtypes = [wintypes.DWORD,
            wintypes.HANDLE, wintypes.HANDLE, wintypes.DWORD,
            ctypes.POINTER(ctypes.c_void_p)]
        self.lib.ConptyResizePseudoConsole.argtypes = [ctypes.c_void_p,
            wintypes.DWORD]
        self.lib.ConptyClosePseudoConsole.argtypes = [ctypes.c_void_p]
        self.size = (sx, sy, cw, ch)
        self.lock = threading.Lock()
        self.data = bytearray()
        self.seen = b""
        self.eof = False

        child_in, self.input = wintypes.HANDLE(), wintypes.HANDLE()
        self.output, child_out = wintypes.HANDLE(), wintypes.HANDLE()
        check(kernel32.CreatePipe(child_in, self.input, None, 0))
        check(kernel32.CreatePipe(self.output, child_out, None, 0))
        self.console = ctypes.c_void_p()
        result = self.lib.ConptyCreatePseudoConsole(sy << 16 | sx, child_in,
            child_out, 0, ctypes.byref(self.console))
        if result != 0:
            raise OSError("ConptyCreatePseudoConsole: %#x" % result)
        kernel32.CloseHandle(child_in)
        kernel32.CloseHandle(child_out)

        size = ctypes.c_size_t()
        kernel32.InitializeProcThreadAttributeList(None, 1, 0, size)
        attributes = ctypes.create_string_buffer(size.value)
        check(kernel32.InitializeProcThreadAttributeList(attributes, 1, 0,
            size))
        check(kernel32.UpdateProcThreadAttribute(attributes, 0,
            ATTRIBUTE_PSEUDOCONSOLE, self.console,
            ctypes.sizeof(ctypes.c_void_p), None, None))
        si = STARTUPINFO()
        si.cb = ctypes.sizeof(si)
        si.dwFlags = STARTF_USESTDHANDLES
        si.lpAttributeList = ctypes.addressof(attributes)
        self.process = PROCESS_INFORMATION()
        block = "".join("%s=%s\0" % item for item in sorted(env.items(),
            key=lambda item: item[0].upper())) + "\0"
        check(kernel32.CreateProcessW(None, subprocess.list2cmdline(args),
            None, None, False,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
            ctypes.create_unicode_buffer(block), None, ctypes.byref(si),
            ctypes.byref(self.process)))
        kernel32.CloseHandle(self.process.hThread)
        self.pid = self.process.dwProcessId
        threading.Thread(target=self.reader, daemon=True).start()

    def reader(self):
        buf = ctypes.create_string_buffer(65536)
        n = wintypes.DWORD()
        while kernel32.ReadFile(self.output, buf, len(buf), n, None) and \
                n.value != 0:
            data = buf.raw[:n.value]
            with self.lock:
                self.data.extend(data)
            self.answer(data)
        self.eof = True

    def answer(self, data):
        """Answer the size queries that stand in for TIOCGWINSZ pixels."""
        self.seen += data
        end = 0
        for query in re.finditer(rb"\033\[(1[468])t", self.seen):
            end = query.end()
            sx, sy, cw, ch = self.size
            if query[1] == b"14":
                self.write(b"\033[4;%d;%dt" % (sy * ch, sx * cw))
            elif query[1] == b"16":
                self.write(b"\033[6;%d;%dt" % (ch, cw))
            else:
                self.write(b"\033[8;%d;%dt" % (sy, sx))
        self.seen = self.seen[end:][-8:]

    def write(self, data):
        n = wintypes.DWORD()
        check(kernel32.WriteFile(self.input, data, len(data), n, None))

    def take(self):
        with self.lock:
            data = bytes(self.data)
            self.data.clear()
        return data

    def resize(self, sx, sy, cw, ch):
        self.size = (sx, sy, cw, ch)
        self.lib.ConptyResizePseudoConsole(self.console, sy << 16 | sx)

    def close(self):
        if self.console is None:
            return
        kernel32.WaitForSingleObject(self.process.hProcess, 5000)
        self.lib.ConptyClosePseudoConsole(self.console)
        self.console = None
        kernel32.CloseHandle(self.process.hProcess)
        kernel32.CloseHandle(self.input)
