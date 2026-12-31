"""Check the frontend through MIR on reproducible incomplete editor buffers."""

from __future__ import annotations

import argparse
from collections.abc import Iterator
from pathlib import Path
import random
import subprocess
from tempfile import TemporaryDirectory

import check_process
from check_runner import CheckRunner, add_jobs, task
from test_frontend import ROOT, RunnerOptions


SEEDS = (8, 20261212, 20261213)


def mutations(source: Path) -> Iterator[tuple[str, str]]:
    text = source.read_bytes().decode("utf-8")
    for seed in SEEDS:
        rng = random.Random(f"{seed}/{source.relative_to(ROOT).as_posix()}")
        stop = rng.randrange(len(text))
        yield f"cut at {stop} (seed {seed})", text[:stop]
        begin = rng.randrange(len(text))
        end = rng.randrange(begin + 1, len(text) + 1)
        yield f"delete [{begin}, {end}) (seed {seed})", text[:begin] + text[end:]


def needs_std(compiler: Path, path: Path, directory: Path) -> bool:
    if b"std" in path.read_bytes():
        return True
    try:
        result = check_process.run(
            [compiler, "--no-std", "--emit", "mir", path], cwd=directory, timeout=120,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False,
        )
    except subprocess.TimeoutExpired as error:
        raise AssertionError(f"{path.relative_to(ROOT)} standard library probe timed out") from error
    return b"error[type.iterator-step-missing]" in result.stderr


def check_file(compiler: Path, path: Path) -> tuple[int, bool]:
    total = 0
    with TemporaryDirectory(dir=compiler.parent) as directory:
        cwd = Path(directory)
        scratch = cwd / path.name
        shipped_std = needs_std(compiler, path, cwd)
        options = () if shipped_std else ("--no-std",)
        for edit, code in mutations(path):
            scratch.write_bytes(code.encode("utf-8"))
            description = f"{path.relative_to(ROOT)} {edit}"
            # On Windows the compiler writes MIR faster to a pipe than to NUL.
            try:
                result = check_process.run(
                    [compiler, *options, "--emit", "mir", scratch], cwd=cwd, timeout=120,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False,
                )
            except subprocess.TimeoutExpired as error:
                raise AssertionError(f"{description} timed out") from error
            # A normal rejection has a source diagnostic. A caught exception,
            # an assertion or an internal MIR validation failure is still a bug.
            if (result.returncode not in (0, 1) or (result.returncode and b": error[" not in result.stderr)
                    or b"error[mir.invalid" in result.stderr or result.stderr.startswith(b"error: ")):
                raise AssertionError(f"{description} returned {result.returncode}\n{result.stderr[-1600:]!r}")
            del result
            total += 1
    return total, shipped_std


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    inputs = [path for root in ("examples", "tools/run", "tests") for path in sorted((ROOT / root).rglob("*.aoo"))]

    checks = CheckRunner(options.jobs)
    tasks = (task(check_file, compiler, path, label=path.relative_to(ROOT).as_posix()) for path in inputs)
    total = 0
    with_std = 0
    for i, (count, shipped_std) in enumerate(checks.iterate(tasks), 1):
        total += count
        with_std += shipped_std
        if i % 20 == 0:
            print(f"checked {total} edits across {i} files", flush=True)
    checks.finish()
    print(f"Checked {with_std} files with the standard library and {len(inputs) - with_std} with --no-std.")
    print(f"passed {total} truncations and deletions across {len(inputs)} files with seeds {SEEDS}")


if __name__ == "__main__":
    main()