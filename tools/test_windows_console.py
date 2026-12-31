"""Verify Windows console cell output and redirected standard streams."""
from __future__ import annotations

import argparse
import ctypes as c
from ctypes import wintypes as w
from pathlib import Path
import subprocess as sp
import sys
import traceback

from check_runner import CheckRunner, add_jobs, isolated
from test_backend import compile_ok
from test_frontend import RunnerOptions, check


class Coord(c.Structure):
    _fields_ = [("x", w.SHORT), ("y", w.SHORT)]
    x: int
    y: int


class Screen(c.Structure):
    _fields_ = [
        ("size", Coord), ("cursor", Coord), ("attributes", w.WORD),
        ("window", w.SMALL_RECT), ("maximum", Coord),
    ]
    size: Coord
    cursor: Coord


class Console:
    def __init__(self) -> None:
        kernel = c.WinDLL("kernel32", use_last_error=True)
        kernel.GetStdHandle.argtypes = [w.DWORD]
        kernel.GetStdHandle.restype = w.HANDLE
        kernel.GetConsoleScreenBufferInfo.argtypes = [w.HANDLE, c.POINTER(Screen)]
        kernel.GetConsoleMode.argtypes = [w.HANDLE, c.POINTER(w.DWORD)]
        kernel.ReadConsoleOutputCharacterW.argtypes = [w.HANDLE, w.LPWSTR, w.DWORD, Coord, c.POINTER(w.DWORD)]
        kernel.FillConsoleOutputCharacterW.argtypes = [w.HANDLE, w.WCHAR, w.DWORD, Coord, c.POINTER(w.DWORD)]
        kernel.SetConsoleCursorPosition.argtypes = [w.HANDLE, Coord]
        kernel.SetConsoleOutputCP.argtypes = [w.UINT]
        kernel.WriteConsoleW.argtypes = [w.HANDLE, w.LPCWSTR, w.DWORD, c.POINTER(w.DWORD), w.LPVOID]
        self.kernel = kernel
        self.output = w.HANDLE(kernel.GetStdHandle(-11))
        for kind in (-11, -12):
            mode = w.DWORD()
            self.checked(kernel.GetConsoleMode(kernel.GetStdHandle(kind), c.byref(mode)))

    @staticmethod
    def checked(result: int) -> None:
        if not result:
            raise c.WinError(c.get_last_error())

    def info(self) -> Screen:
        result = Screen()
        self.checked(self.kernel.GetConsoleScreenBufferInfo(self.output, c.byref(result)))
        return result

    def clear(self) -> None:
        actual = w.DWORD()
        origin = Coord(0, 0)
        self.checked(self.kernel.FillConsoleOutputCharacterW(self.output, " ", self.info().size.x * 16, origin, c.byref(actual)))
        self.checked(self.kernel.SetConsoleCursorPosition(self.output, origin))

    def read(self) -> str:
        info = self.info()
        rows: list[str] = []
        for row in range(info.cursor.y + 1):
            size = info.size.x if row < info.cursor.y else info.cursor.x
            if size:
                text = c.create_unicode_buffer(size + 1)
                actual = w.DWORD()
                self.checked(self.kernel.ReadConsoleOutputCharacterW(self.output, text, size, Coord(0, row), c.byref(actual)))
                rows.append(c.wstring_at(c.addressof(text), actual.value).rstrip())
        return "\n".join(rows).rstrip()

    def reference(self, text: str) -> str:
        self.clear()
        if not text:
            return ""
        count = len(text.encode("utf-16-le")) // 2
        actual = w.DWORD()
        self.checked(self.kernel.WriteConsoleW(self.output, text, count, c.byref(actual), None))
        check(actual.value == count, "the console did not accept the complete wide reference")
        return self.read()


def console_cases(root: Path, builtin_message: str) -> int:
    console = Console()
    regular_out = "中out1\r\nout2\r\n😀".encode() + b"\xff\0\xe4"
    regular_err = "文\r\nerr1\r\nerr2\r\n".encode()
    replacement = "😀\ufffd\0\ufffd"
    normal = (
        (None, None, "中文\r\nout1\r\nout2\r\nerr1\r\nerr2\r\n" + replacement, None, None),
        (sp.PIPE, None, "文\r\nerr1\r\nerr2\r\n", regular_out, None),
        (None, sp.PIPE, "中out1\r\nout2\r\n" + replacement, None, regular_err),
        (sp.PIPE, sp.PIPE, "", regular_out, regular_err),
    )
    runs = 0
    for codepage in (437, 65001):
        console.checked(console.kernel.SetConsoleOutputCP(codepage))
        for out, err, screen, stdout, stderr in normal:
            expected = console.reference(screen)
            console.clear()
            result = sp.run([root / "regular.exe"], stdout=out, stderr=err, timeout=30, check=False)
            check(result.returncode == 0 and result.stdout == stdout and result.stderr == stderr, repr(result))
            check(console.read() == expected, f"CP {codepage}: {console.read()!r} != {expected!r}")
            runs += 1
        for name, message in (("builtin", builtin_message), ("user", "panic: 错误😀\r\n")):
            prefix = "before:\ufffd" if name == "user" else "before:"
            expected = console.reference(prefix + message)
            console.clear()
            result = sp.run([root / f"{name}.exe"], timeout=30, check=False)
            check(result.returncode == 3 and console.read() == expected,
                  f"CP {codepage} {name}: exit {result.returncode}, {console.read()!r} != {expected!r}")
            merged = sp.run([root / f"{name}.exe"], stdout=sp.PIPE, stderr=sp.STDOUT, timeout=30, check=False)
            check(merged.returncode == 3 and merged.stdout == b"before:\xe4" + message.encode(), repr(merged))
            runs += 2
        check(console.kernel.GetConsoleOutputCP() == codepage, "the program changed the console code page")
    return runs


def run_console(compiler: Path, directory: Path, *flags: str) -> None:
    source = directory / "内建.aoo"
    fixture = Path(__file__).parent / "run" / "windows_console.aoo"
    source.write_bytes(fixture.read_bytes())
    for name in ("regular", "builtin", "user"):
        options = () if name == "regular" else ("--flag", name)
        compile_ok(compiler, directory, source, *flags, *options, "-o", directory / f"{name}.exe")
    text = source.read_text(encoding="utf-8")
    at = text.index("1 / divisor")
    line = text.count("\n", 0, at) + 1
    column = at - text.rfind("\n", 0, at)
    builtin = f"panic: division by zero\r\nat {source}:{line}:{column}\r\n"
    message = directory / "message.txt"
    message.write_bytes(builtin.encode())
    status = directory / "status.txt"
    from _winapi import GetModuleFileName
    launch = sp.STARTUPINFO(dwFlags=sp.STARTF_USESHOWWINDOW, wShowWindow=sp.SW_HIDE)
    result = sp.run([GetModuleFileName(0), "-B", __file__, "--console-child", directory],
                    creationflags=sp.CREATE_NEW_CONSOLE, startupinfo=launch, timeout=120, check=False)
    evidence = status.read_text(encoding="utf-8") if status.is_file() else "<no console probe result>"
    check(result.returncode == 0, evidence)
    print(evidence)


def main() -> None:
    if len(sys.argv) == 3 and sys.argv[1] == "--console-child":
        directory = Path(sys.argv[2])
        status = directory / "status.txt"
        try:
            count = console_cases(directory, (directory / "message.txt").read_bytes().decode())
            status.write_text(f"Passed {count} real console and redirection runs", encoding="utf-8")
        except Exception:
            status.write_text(traceback.format_exc(), encoding="utf-8")
            raise SystemExit(1) from None
        return

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    runner = CheckRunner(options.jobs)
    runner.run([isolated(run_console, compiler, *flags) for flags in ((), ("-O2",))])
    runner.finish()


if __name__ == "__main__":
    main()