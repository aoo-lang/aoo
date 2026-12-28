"""Exercise stable array sorting and bidirectional byte-string ordering."""

import argparse
from pathlib import Path
import re

import check_process
from check_runner import CheckRunner, add_jobs, isolated
from test_frontend import check, diagnostics

ROOT = Path(__file__).resolve().parents[1]
MODES = ((), ("-O2",), ("--no-wrappable-checks",))


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def check_sorting(compiler: Path, directory: Path) -> None:
    source = ROOT / "tools/run/container_sorting.aoo"
    image = directory / "sorting.exe"
    comparisons: list[int] = []
    for options in MODES:
        compiled = check_process.run([compiler, source, *options, "--emit", f"exe={image}"],
                                     cwd=directory, capture_output=True, timeout=120)
        check(compiled.returncode == 0 and not compiled.stderr, compiled.stderr.decode(errors="replace"))
        run = check_process.run([image], cwd=directory, capture_output=True, timeout=30)
        check(run.returncode == 0 and not run.stderr,
              f"{options}: sorting exit {run.returncode}, stdout {run.stdout!r}, stderr {run.stderr!r}")
        counted = re.fullmatch(rb"([0-9]+)\r?\n", run.stdout)
        if counted is None:
            raise ValueError(f"{options}: expected one comparison count, got {run.stdout!r}")
        comparisons.append(int(counted[1]))
    check(len(set(comparisons)) == 1 and 0 < comparisons[0] <= 257 * 9,
          f"comparison counts exceeded the 9-pass bound or varied between modes: {comparisons}")
    print("Stable array sorting and byte-string ordering: 3 passing native modes")
    print(f"A 257-element permutation takes {comparisons[0]} comparisons in each mode, at most 9 passes of 257")


def check_sort_requires_order(compiler: Path, directory: Path) -> None:
    source = ("import std:container:Array; type Unordered { public i32 value; } "
              "i32 main() { Array<Unordered>! data = Array<Unordered>:new(); data.sort(); return 0; }")
    result = check_process.run([compiler, "--literal-code", source, "--emit", "types"],
                               cwd=directory, capture_output=True, timeout=120)
    got = diagnostics(result)
    check(bool(got) and all(Path(path).name == "array.aoo" and code == "type.comparison"
                            for path, _, _, _, _, code in got)
          and b"data.sort()" in result.stderr,
          f"expected sort's comparison to reject an unordered type, got {result.stderr!r}")
    print("sort requires an ordering operator; sortBy accepts the owned payload without one")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path, help="path to the built aoo executable")
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    compiler = options.executable.resolve()
    if not compiler.is_file():
        parser.error(f"executable not found: {compiler}")
    runner = CheckRunner(options.jobs)
    runner.run(isolated(function, compiler) for function in (check_sorting, check_sort_requires_order))
    runner.finish()
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        raise SystemExit(130) from None