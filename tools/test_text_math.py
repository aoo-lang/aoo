"""Exercise byte-text, C string and numeric standard-library interfaces."""

from __future__ import annotations

import argparse
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated
from test_backend import compile_ok, invoke
from test_frontend import RunnerOptions, check


RUN = Path(__file__).resolve().parent / "run"
MODES: tuple[tuple[str, ...], ...] = ((), ("-O2",), ("--no-wrappable-checks",))


def check_native(compiler: Path, cwd: Path, *flags: str) -> int:
    image = cwd / "text_math.exe"
    for name in ("string_text_only.aoo", "text.aoo", "math.aoo"):
        compile_ok(compiler, cwd, RUN / name, *flags, "-o", image, timeout=120)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, f"{name} {flags}: {result!r}")
    for code in (
        'import std:text:String; i32 main() { String text = String:new("a"); text.split(""); return 0; }',
        'import std:text:Text; i32 main() { u8[] text = "a"; text.split(""); return 0; }',
    ):
        compile_ok(compiler, cwd, "--literal-code", code, *flags, "-o", image, timeout=120)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 3 and not result.stdout and result.stderr == b"panic: empty text separator\r\n",
              f"{flags}: {result!r}")
    return 5


def check_abs(compiler: Path, cwd: Path, width: str, minimum: int, *flags: str) -> int:
    image = cwd / "abs.exe"
    variants = ("-value", "abs(value)", "#arith:wrapping(abs(value))")
    for operation in variants:
        prefix = "import std:math:abs; " if operation != "-value" else ""
        source = (f"{prefix}{width}! input = {minimum}{width}; i32 main() {{ "
                  f"{width} value = input; {width} result = {operation}; return if (result == value) 42 else 1; }}")
        compile_ok(compiler, cwd, "--literal-code", source, *flags, "-o", image, timeout=120)
        result = invoke(image, cwd=cwd)
        if "--no-wrappable-checks" in flags:
            check(result.returncode == 42 and not result.stdout and not result.stderr, f"{operation} {width}: {result!r}")
        else:
            check(result.returncode == 3 and not result.stdout
                  and result.stderr.splitlines()[0:1] == [b"panic: integer overflow"], f"{operation} {width}: {result!r}")
            if operation != "-value":
                check(b"math.aoo:" in result.stderr, f"{operation} {width}: {result.stderr!r}")
    return len(variants)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    runner = CheckRunner(options.jobs)
    counts = runner.run([
        *(isolated(check_native, compiler, *flags, label=f"text and math {flags}") for flags in MODES),
        *(isolated(check_abs, compiler, width, minimum, *flags, label=f"abs {width} {flags}")
          for width, minimum in (("i8", -128), ("i16", -32768), ("i64", -9223372036854775808))
          for flags in MODES),
    ])
    runner.finish()
    print(f"Passed {sum(counts)} text, byte, numeric and overflow native checks")


if __name__ == "__main__":
    main()