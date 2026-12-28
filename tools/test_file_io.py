"""Exercise the native process, path, buffered I/O and file interfaces."""

from __future__ import annotations

import argparse
import ctypes as c
from ctypes import wintypes as w
import msvcrt
import os
from pathlib import Path
from shutil import which
import subprocess
import sys
import traceback

from check_runner import CheckRunner, add_jobs, isolated
from test_backend import allocation_shim, compile_ok, invoke
from test_frontend import RunnerOptions, check, diagnostic_messages


RUN = Path(__file__).resolve().parent / "run"
WINDOWS = RUN.parents[1] / "std" / "targets" / "x86_64-windows-msvc"
MODES: tuple[tuple[str, ...], ...] = ((), ("-O2",), ("--no-wrappable-checks",))


def file_contracts(compiler: Path, cwd: Path, *flags: str) -> int:
    image = cwd / "file.exe"
    compile_ok(compiler, cwd, RUN / "file_contracts.aoo", *flags, "-o", image, timeout=240)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"file {flags}: {result!r}")
    return 1


def reader_contracts(compiler: Path, cwd: Path, *flags: str) -> int:
    image = cwd / "reader.exe"
    compile_ok(compiler, cwd, RUN / "reader_contracts.aoo", *allocation_shim(cwd), *flags, "-o", image, timeout=240)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"reader {flags}: {result!r}")
    return 1


def sparse_file(compiler: Path, cwd: Path, *flags: str) -> int:
    kernel = c.WinDLL("kernel32", use_last_error=True)
    kernel.DeviceIoControl.argtypes = [w.HANDLE, w.DWORD, w.LPVOID, w.DWORD, w.LPVOID, w.DWORD, c.POINTER(w.DWORD), w.LPVOID]
    kernel.DeviceIoControl.restype = w.BOOL
    with (cwd / "sparse.bin").open("wb") as stream:
        transferred = w.DWORD()
        if not kernel.DeviceIoControl(msvcrt.get_osfhandle(stream.fileno()), 0x900C4, None, 0, None, 0,
                                      c.byref(transferred), None):
            raise c.WinError(c.get_last_error())
    image = cwd / "sparse.exe"
    compile_ok(compiler, cwd, RUN / "file_sparse.aoo", *flags, "-o", image, timeout=240)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"sparse file {flags}: {result!r}")
    return 1

def file_failures(compiler: Path, cwd: Path, *flags: str) -> int:
    obj = cwd / "file-failures-api.obj"
    image = cwd / "file-failures.exe"
    header = WINDOWS / "native_io.h"
    compile_ok(compiler, cwd, RUN / "file_failures_api.aoo", "--no-std", header, *flags, "--emit", f"obj={obj}",
               timeout=240)
    original = WINDOWS / "file.aoo"
    text = original.read_text(encoding="utf-8")
    bindings = "import \"C\":{CloseHandle, CreateFileW, GetFileSizeEx, GetLastError, ReadFile, SetFilePointerEx, WriteFile};"
    aliases = """import "C":{
    fixtureCloseHandle as CloseHandle,
    fixtureCreateFile as CreateFileW,
    GetFileSizeEx,
    GetLastError,
    ReadFile,
    SetFilePointerEx,
    fixtureWriteFile as WriteFile
};"""
    check(text.count(bindings) == 1, "file failure probe must replace exactly the three native bindings")
    adapted = cwd / "file.aoo"
    adapted.write_text(text.replace(bindings, aliases), encoding="utf-8", newline="\n")
    compile_ok(compiler, cwd, RUN / "file_failures.aoo", "--no-std-module", "std:file", adapted, WINDOWS / "file_ops.aoo",
               header, RUN / "file_failures.h", obj, *flags, "-o", image, timeout=240)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"injected file failures {flags}: {result!r}")
    return 1

def process(compiler: Path, cwd: Path, *flags: str) -> int:
    image = cwd / "process Ω 🍁.exe"
    compile_ok(compiler, cwd, RUN / "process_paths.aoo", *flags, "-o", image, timeout=240)
    environment = dict(os.environ, AOO_ROUND15_VALUE="字符🍁", AOO_ROUND15_EMPTY="")
    environment.pop("AOO_ROUND15_MISSING", None)
    result = invoke(image, "", "two words", 'a"b', 'x\\\\"y', "ends\\", "中文", "🍁", cwd=cwd, env=environment)
    check(result.returncode == 42 and result.stdout == b"process exit" and not result.stderr, f"process {flags}: {result!r}")
    return 1


def redirected_input(compiler: Path, cwd: Path, *flags: str) -> int:
    image = cwd / "stdin.exe"
    compile_ok(compiler, cwd, RUN / "standard_input.aoo", *flags, "-o", image, timeout=240)
    text = "甲🍁\r\nleaf ending\n".encode() + b"\x1a\r\nx\0\xff"
    result = subprocess.run([image], cwd=cwd, input=text, capture_output=True, check=False, timeout=30)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"piped stdin {flags}: {result!r}")
    staged = cwd / "stdin.bin"
    staged.write_bytes(text)
    with staged.open("rb") as stream:
        result = subprocess.run([image], cwd=cwd, stdin=stream, capture_output=True, check=False, timeout=30)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"file stdin {flags}: {result!r}")
    return 2


class KeyEvent(c.Structure):
    _fields_ = [
        ("down", w.BOOL), ("repeat", w.WORD), ("key", w.WORD), ("scan", w.WORD),
        ("unit", w.WORD), ("modifiers", w.DWORD),
    ]


class InputEvent(c.Structure):
    _fields_ = [("kind", w.WORD), ("key", KeyEvent)]


def console_child(cwd: Path) -> None:
    kernel = c.WinDLL("kernel32", use_last_error=True)
    kernel.GetStdHandle.argtypes = [w.DWORD]
    kernel.GetStdHandle.restype = w.HANDLE
    kernel.GetConsoleMode.argtypes = [w.HANDLE, c.POINTER(w.DWORD)]
    kernel.SetConsoleMode.argtypes = [w.HANDLE, w.DWORD]
    kernel.SetConsoleCP.argtypes = [w.UINT]
    kernel.GetConsoleCP.restype = w.UINT
    kernel.FlushConsoleInputBuffer.argtypes = [w.HANDLE]
    kernel.WriteConsoleInputW.argtypes = [w.HANDLE, c.POINTER(InputEvent), w.DWORD, c.POINTER(w.DWORD)]
    handle = kernel.GetStdHandle(-10)
    mode = w.DWORD()
    if not kernel.GetConsoleMode(handle, c.byref(mode)):
        raise c.WinError(c.get_last_error())
    if not kernel.SetConsoleMode(handle, 3):
        raise c.WinError(c.get_last_error())

    text = ("A" * 254 + "甲🍁\rleaf ending\rw\x1aide\r" + "A" * 256 + "\x1a\r\x1a\rignored\r").encode("utf-16-le")
    units = [int.from_bytes(text[offset:offset + 2], "little") for offset in range(0, len(text), 2)]
    def key_event(unit: int) -> InputEvent:
        virtual_key, scan_code, controls = {13: (13, 28, 0), 26: (90, 44, 8)}.get(unit, (0, 0, 0))
        return InputEvent(1, KeyEvent(1, 1, virtual_key, scan_code, unit, controls))

    records = (InputEvent * len(units))(*(key_event(unit) for unit in units))
    for code_page in (437, 65001):
        count = w.DWORD()
        if not kernel.SetConsoleCP(code_page) or not kernel.FlushConsoleInputBuffer(handle):
            raise c.WinError(c.get_last_error())
        if not kernel.WriteConsoleInputW(handle, records, len(units), c.byref(count)):
            raise c.WinError(c.get_last_error())
        check(count.value == len(units), "console did not accept the complete wide input")
        result = subprocess.run([cwd / "console-input.exe"], cwd=cwd, capture_output=True, check=False, timeout=30)
        check(result.returncode == 42 and not result.stdout and not result.stderr, f"console input CP {code_page}: {result!r}")
        check(kernel.GetConsoleCP() == code_page, f"console input CP {code_page} was modified")


def console_input(compiler: Path, cwd: Path, *flags: str) -> int:
    from _winapi import GetModuleFileName

    image = cwd / "console-input.exe"
    compile_ok(compiler, cwd, RUN / "standard_input.aoo", "--flag", "console", *flags, "-o", image, timeout=240)
    status = cwd / "console-status.txt"
    hidden = subprocess.STARTUPINFO(dwFlags=subprocess.STARTF_USESHOWWINDOW, wShowWindow=subprocess.SW_HIDE)
    result = subprocess.run([GetModuleFileName(0), "-B", __file__, "--console-child", cwd],
                            creationflags=subprocess.CREATE_NEW_CONSOLE, startupinfo=hidden, timeout=90, check=False)
    evidence = status.read_text(encoding="utf-8") if status.is_file() else "no console input result"
    check(result.returncode == 0, evidence)
    return 2

def invalid_ownership(compiler: Path, cwd: Path) -> int:
    cases = (
        ("import std:file:File; i32 main() { File f = File:open(\"sample\") else return 0; "
         "f.close(); return f.position() as i32; }", "own.use-void"),
        ("import std:{file:File, io:Writer}; i32 main() { File f = File:open(\"sample\") else return 0; "
         "Writer w = Writer:new(~f); return f.position() as i32; }", "own.use-void"),
        ("import std:{file:File, io:Writer}; i32 main() { File f = File:open(\"sample\") else return 0; "
         "Writer! w = Writer:new(~f); w.close(); w.append(\"x\"); return 0; }", "own.use-void"),
        ("import std:io:read; i32 main() => 0;", "resolve.missing-export"),
    )
    for code, issue in cases:
        result = invoke(compiler, "--literal-code", code, "--emit", f"mir={cwd / 'invalid.jsonl'}", cwd=cwd, timeout=240)
        issues = tuple(record[7] for record, _ in diagnostic_messages(result))
        check(result.returncode == 1 and issues == (issue,), result.stderr.decode(errors="replace"))
    print(f"Passed {len(cases)} ownership and module diagnostics", flush=True)
    return 0


def module_order(compiler: Path, cwd: Path) -> int:
    standard = WINDOWS.parents[1]
    files = [WINDOWS / "file.aoo", WINDOWS / "file_ops.aoo", standard / "io/reader.aoo", standard / "io/writer.aoo"]
    code = (
        'import module std:file; import std:{text:String, io:{Reader, Writer}}; '
        'i32 main() { Reader! reader = file:open("input") else return 1; '
        'Writer! writer = file:create("output") else return 2; '
        'String line = reader.readLine() else return 3; writer.append(line[..]); writer.close() else return 4; return 0; }'
    )
    for order in (files, list(reversed(files))):
        compile_ok(compiler, cwd, *order, "--literal-code", code, "--emit", f"mir={cwd / 'order.jsonl'}", timeout=240)
    print("Passed buffered file module dependency checks in both input orders", flush=True)
    return 0

def main() -> None:
    if len(sys.argv) == 3 and sys.argv[1] == "--console-child":
        cwd = Path(sys.argv[2])
        try:
            console_child(cwd)
            (cwd / "console-status.txt").write_text("passed", encoding="utf-8")
        except Exception:
            (cwd / "console-status.txt").write_text(traceback.format_exc(), encoding="utf-8")
            raise SystemExit(1) from None
        return
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    check(which("cl") is not None, "run from an x64 Visual Studio developer environment")
    runner = CheckRunner(options.jobs)
    counts = runner.run([
        *(isolated(file_contracts, compiler, *flags, label=f"file {flags}") for flags in MODES),
        *(isolated(reader_contracts, compiler, *flags, label=f"reader {flags}") for flags in MODES),
        *(isolated(file_failures, compiler, *flags, label=f"file failures {flags}") for flags in MODES),
        *(isolated(process, compiler, *flags, label=f"process/paths {flags}")
          for flags in (*MODES, ("-O2", "--windows-subsystem", "windows"))),
        *(isolated(redirected_input, compiler, *flags, label=f"standard input {flags}") for flags in MODES),
        *(isolated(sparse_file, compiler, *flags, label=f"sparse file {flags}") for flags in MODES),
        *(isolated(console_input, compiler, *flags, label=f"console input {flags}") for flags in ((), ("-O2",))),
        isolated(invalid_ownership, compiler),
        isolated(module_order, compiler),
    ])
    runner.finish()
    print(f"Passed {sum(counts)} file, reader, process, path and redirected-input runs")


if __name__ == "__main__":
    main()