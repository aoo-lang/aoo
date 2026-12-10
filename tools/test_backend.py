"""Compile and run the Windows x64 slice. Linking requires an x64 VS developer environment."""

from __future__ import annotations

import argparse
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory

from test_frontend import RunnerOptions, check


CASES = Path(__file__).resolve().parent / "run"
EXITS = {
    "minimal": 7, "calls": 42, "floating": 42, "layout": 42, "pointer": 42,
    "array": 15, "range": 13, "slice": 12, "tagged": 42, "untagged": 86, "literal": 100,
    "generic": 42, "evaluation": 21, "nullable": 42, "equality": 42, "empty_slice": 0, "mutable_view": 42,
    "propagation": 42, "destruction": 42, "transfers": 42, "ownership_views": 42, "partial_contract": 42, "dup_modes": 42,
    "c_keyword_types": 42,
}
# Each marker begins at the source location of the operation that must panic.
PANICS = {
    "overflow": ("integer overflow", "a + b"),
    "division": ("division by zero", "a / b"),
    "div_overflow": ("integer overflow", "a % b"),
    "shift": ("shift out of range", "a << count"),
    "bounds": ("index out of bounds", "a[i]"),
    "slice_bounds": ("slice out of bounds", "a[i..]"),
    "wrapping": ("integer overflow", "a + b"),
}


def invoke(exe: Path, *args: str | Path, cwd: Path) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run([exe, *args], capture_output=True, cwd=cwd, timeout=60, check=False)


def compile_ok(compiler: Path, cwd: Path, *args: str | Path) -> bytes:
    result = invoke(compiler, *args, cwd=cwd)
    check(result.returncode == 0 and not result.stderr, f"{args}: {result.stderr.decode(errors='replace')}")
    return result.stdout


def run_case(compiler: Path, cwd: Path, name: str, expected: int | tuple[str, str], *flags: str) -> None:
    source = CASES / f"{name}.aoo"
    image = cwd / "program.exe"
    compile_ok(compiler, cwd, source, *flags, "-o", image)
    result = invoke(image, cwd=cwd)
    check(not result.stdout, f"{name}: unexpected stdout {result.stdout!r}")
    if isinstance(expected, int):
        check(result.returncode == expected and not result.stderr,
              f"{name}: exit {result.returncode}, expected {expected}, stderr {result.stderr!r}")
    else:
        reason, marker = expected
        text = source.read_text(encoding="utf-8")
        offset = text.index(marker)
        line = text.count("\n", 0, offset) + 1
        column = offset - text.rfind("\n", 0, offset)
        message = f"panic: {reason}\nat {source}:{line}:{column}\n".encode()
        check(result.returncode != 0 and result.stderr.replace(b"\r\n", b"\n") == message,
              f"{name}: exit {result.returncode}, stderr {result.stderr!r}, expected {message!r}")


def outputs(compiler: Path, cwd: Path) -> None:
    sample = CASES / "minimal.aoo"
    flags = ("--target", "x86_64-windows-msvc")
    compile_ok(compiler, cwd, "--literal-code", "module empty;", "-c", *flags)
    obj = (cwd / "a.obj").read_bytes()
    machine, sections = struct.unpack_from("<HH", obj)
    check(machine == 0x8664 and sections > 0, "invalid AMD64 COFF header")
    for kind, marker in (("ir", b'i32 @main('), ("asm", b'main:')):
        args = (sample, "--dump", kind, "-O2", "--optimize-for", "size")
        stdout = compile_ok(compiler, cwd, *args)
        check(marker in stdout, f"invalid {kind} dump")
        dest = cwd / kind
        compile_ok(compiler, cwd, *args, "--dump-to", dest)
        check(dest.read_bytes() == stdout.replace(b"\r\n", b"\n"), f"{kind} file differs from stdout")
    image = cwd / "existing.exe"
    image.write_bytes(b"original")
    for code in ("module library;", "i32 main() { ... }", "i32 main() => 2147483647 + 1;"):
        result = invoke(compiler, "--literal-code", code, "--no-wrappable-checks", "--output", image, cwd=cwd)
        check(result.returncode and result.stderr and image.read_bytes() == b"original", f"failed output replaced for {code}")
    copied = cwd / "input.aoo"
    copied.write_bytes(sample.read_bytes())
    result = invoke(compiler, copied, "-o", copied, cwd=cwd)
    check(result.returncode and copied.read_bytes() == sample.read_bytes(), "output overwrote its source")
    help_text = compile_ok(compiler, cwd, "--help").decode()
    for option in ("-O ", "--target ", "--optimize-for ", "--no-wrappable-checks", "--dump ", "--dump-to ", "--literal-code "):
        check(any(line.startswith("  " + option) for line in help_text.splitlines()), f"help alignment of {option}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    compiler = parser.parse_args(namespace=RunnerOptions()).executable.resolve()
    with TemporaryDirectory() as temp:
        cwd = Path(temp)
        outputs(compiler, cwd)
        for name, expected in EXITS.items():
            run_case(compiler, cwd, name, expected)
        optimized = ("destruction", "transfers")
        for name in optimized:
            run_case(compiler, cwd, name, EXITS[name], "-O2")
        for name, panic in PANICS.items():
            run_case(compiler, cwd, name, panic)
        run_case(compiler, cwd, "wrapping", 1, "--no-wrappable-checks", "-O2")
        run_case(compiler, cwd, "shift", 4, "--no-wrappable-checks")
        for name in ("division", "bounds", "slice_bounds", "div_overflow"):
            run_case(compiler, cwd, name, PANICS[name], "--no-wrappable-checks", "-O2")
    print(f"Passed {len(EXITS) + len(optimized) + len(PANICS) + 6} native runs and CLI output checks.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())