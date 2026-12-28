"""Verify standard-library numeric formatting and Unicode column widths."""

import argparse
from bisect import bisect_right
from pathlib import Path
import re
from subprocess import CompletedProcess

import check_process
from check_runner import CheckRunner, add_jobs, isolated
from test_frontend import check, diagnostics

ROOT = Path(__file__).resolve().parents[1]
RUN = ROOT / "tools" / "run"
WIDTH_DATA = ROOT / "libs/llvm/llvm/lib/Support/UnicodeCharSetsGenerated.cpp"
MODES = ((), ("-O2",), ("--no-wrappable-checks",))

GOLDEN = (
    "0.1/0.1/1.0/1e16/-0.0/-0.0\n"
    "1e-5/0.0001/1000000000000000.0/1e16\n"
    "1e-45/1.1754942e-38/1.1754944e-38/3.4028235e38\n"
    "5e-324/2.225073858507201e-308/2.2250738585072014e-308/1.7976931348623157e308\n"
    "0.99999994/1.0/1.0000001\n"
    "0.9999999999999999/1.0/1.0000000000000002\n"
    "1.8014398509481984e16/1.8014398509481982e16\n"
    "8.263199609878108e121\n"
    "inf/-inf/nan/inf/-inf/nan\n"
    "1.2/1.4/1.38/0.12/0.01\n"
    "1.12/-1.38/2/4/10.00\n"
    "0.1/0.06/-0.0000/-0.000\n"
    "inf/-inf/nan\n"
    "2a/2a/2a/0000002a/0/ffffffffffffffff/ffffffff\n"
    "A中🙂\0\U0010ffff���/65\n"
    "[  中][中  ][ 中 ][ e\u0301 ][ 👩‍💻 ][abc ][abcd][abcd][  中]\n"
).encode("utf-8")


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def native(compiler: Path, directory: Path, sources: tuple[Path, ...], flags: tuple[str, ...]) -> CompletedProcess[bytes]:
    image = directory / "program.exe"
    result = check_process.run([compiler, *sources, "--emit", f"exe={image}", *flags],
                               cwd=directory, capture_output=True, timeout=120)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode(errors="replace"))
    return check_process.run([image], cwd=directory, capture_output=True, timeout=120)


def check_numeric(compiler: Path, directory: Path) -> None:
    for flags in MODES:
        result = native(compiler, directory, (RUN / "format_numeric.aoo",), flags)
        check(result.returncode == 0 and not result.stderr and result.stdout.replace(b"\r\n", b"\n") == GOLDEN,
              f"{flags}: exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")
    print("Numeric display and formatting wrappers: 3 passing native modes")


def intervals(source: str, table: str, count: int) -> list[tuple[int, int]]:
    boundary = f"Generated{table}CharacterRangesData[] = {{"
    data = source.split(boundary, 1)[1].split("\n};", 1)[0]
    ranges = [(int(left, 16), int(right, 16))
              for left, right in re.findall(r"\{(0x[\dA-F]+), (0x[\dA-F]+)\}", data)]
    check(len(ranges) == count, f"expected {count} {table} ranges, got {len(ranges)}")
    return ranges


def check_widths(compiler: Path, directory: Path) -> None:
    source = WIDTH_DATA.read_text(encoding="utf-8")
    check("Unicode 18.0 Character Database" in source, "expected pinned Unicode 18.0 source")
    combining = intervals(source, "Combining", 365)
    wide = intervals(source, "DoubleWidth", 126)
    combining_starts = [start for start, _ in combining]
    wide_starts = [start for start, _ in wide]

    def contains(ranges: list[tuple[int, int]], starts: list[int], point: int) -> bool:
        index = bisect_right(starts, point) - 1
        return index >= 0 and point <= ranges[index][1]

    points = {0, 0x7F, 0x80, 0x200C, 0x200D, 0x200E, 0x10FFFF}
    for start, end in combining + wide:
        points.update((start - 1, start, end, end + 1))
    entries: list[str] = []
    for point in sorted(points):
        width = 1
        if point == 0x200D or contains(combining, combining_starts, point):
            width = 0
        elif contains(wide, wide_starts, point):
            width = 2
        entries.append(f"{point}, {width}")
    fixture = directory / "width_fixture.aoo"
    fixture.write_text(f"module format_width_fixture; export u32[{len(entries) * 2}] checks = ["
                       + ",\n".join(entries) + "];", encoding="utf-8", newline="\n")
    expected = f"{len(entries)}\n".encode("utf-8")
    for flags in MODES:
        result = native(compiler, directory, (RUN / "format_widths.aoo", fixture), flags)
        check(result.returncode == 0 and not result.stderr and result.stdout.replace(b"\r\n", b"\n") == expected,
              f"{flags}: exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")
    print(f"Unicode width: {len(entries)} distinct range endpoints and neighbors in each of 3 native modes")


def check_decimal_reader(compiler: Path, directory: Path) -> None:
    fixture = ROOT / "tools/fixtures/format_decimal_locale.h"
    inputs = (RUN / "format_decimal_read.aoo", fixture)
    for flags in MODES:
        result = native(compiler, directory, inputs, flags)
        check(result.returncode == 0 and not result.stdout and not result.stderr,
              f"{flags}: decimal reader probe {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")
    print("Decimal reading: syntax, bounds, exact midpoints, signed underflow and long numbers under a comma locale")


def check_hex_constraint(compiler: Path, directory: Path) -> None:
    for operand in ("42i32", "-1i32"):
        code = f"import std:format:hex; i32 main() {{ auto value = hex({operand}); return 0; }}"
        result = check_process.run([compiler, "--literal-code", code, "--emit", "types"],
                                   cwd=directory, capture_output=True, timeout=120)
        errors = diagnostics(result)
        check(any(error[0] == "<literal-code>" and error[1] == 1 for error in errors)
              and all(error[-1] == "type.constraint" for error in errors)
              and b"i32` does not meet the requirement `UnsignedInteger`" in result.stderr,
              f"{operand}: expected unsigned-integer constraint failure, got {result.stderr!r}")
    print("Hex rejects positive and negative signed integers")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path, help="path to the built aoo executable")
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    compiler = options.executable.resolve()
    if not compiler.is_file():
        parser.error(f"executable not found: {compiler}")
    runner = CheckRunner(options.jobs)
    checks = (check_numeric, check_widths, check_decimal_reader, check_hex_constraint)
    runner.run(isolated(function, compiler) for function in checks)
    runner.finish()
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        raise SystemExit(130) from None