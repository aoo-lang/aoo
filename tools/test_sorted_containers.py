"""Check public ordered containers and private B-tree structure."""

from __future__ import annotations

import argparse
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated
from test_backend import compile_ok, invoke
from test_frontend import RunnerOptions, check, diagnostic_messages


ROOT = Path(__file__).resolve().parents[1]
RUN = ROOT / "tools" / "run"
CONTAINERS = ROOT / "std" / "container"


def public_and_structure(compiler: Path, cwd: Path, *flags: str) -> int:
    image = cwd / "sorted.exe"
    compile_ok(compiler, cwd, RUN / "sorted_containers.aoo", *flags, "-o", image)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"public {flags}: {result!r}")

    source = cwd / "sorted.aoo"
    shipped = (CONTAINERS / "sorted_map.aoo").read_bytes()
    probes = (RUN / "sorted_tree_invariants.aoo").read_bytes()
    source.write_bytes(shipped + b"\n\n" + probes)
    siblings = tuple(sorted(path for path in CONTAINERS.glob("*.aoo") if path.name != "sorted_map.aoo"))
    caller = "import std:container:testSortedTree; i32 main() => testSortedTree();"
    compile_ok(compiler, cwd, "--no-std-module", "std:container", source, *siblings,
               "--literal-code", caller, *flags, "-o", image)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"structure {flags}: {result!r}")
    return 2


def ordered_constraints(compiler: Path, cwd: Path) -> None:
    cases: tuple[tuple[str, tuple[str, ...]], ...] = (
        ("import std:container:SortedMap; i32 main() { SortedMap<f64, u64> m = SortedMap<f64, u64>:new(); return 0; }",
         ("type.constraint",)),
        ("import std:container:SortedSet; i32 main() { SortedSet<f32> s = SortedSet<f32>:new(); return 0; }",
         ("type.constraint",)),
        ("import std:container:SortedMap; i32 main() { SortedMap<u64, u64> m = SortedMap<u64, u64>:new(); m.get(true); return 0; }",
         ("type.comparison", "type.comparison")),
        ("import std:container:SortedMap; i32 main() { SortedMap<u64, u64>! m = SortedMap<u64, u64>:new(); "
         "for auto! e in m! { *e.key() = 9; } return 0; }", ("own.immutable",)),
    )
    for source, expected in cases:
        result = invoke(compiler, "--literal-code", source, "--emit", f"mir={cwd / 'negative.jsonl'}", cwd=cwd)
        issues = tuple(issue[7] for issue, _ in diagnostic_messages(result))
        check(result.returncode == 1 and issues == expected, result.stderr.decode(errors="replace"))
    print(f"Passed {len(cases)} ordered container diagnostics")


def missing_key(compiler: Path, cwd: Path, *flags: str) -> int:
    image = cwd / "missing.exe"
    base = "import std:container:SortedMap; i32 main() { SortedMap<u64, i32>! values = SortedMap<u64, i32>:new(); "
    for operation in ("return values[7]; }", "values[7]! = 9; return 0; }"):
        compile_ok(compiler, cwd, "--literal-code", base + operation, *flags, "-o", image)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 3 and not result.stdout and result.stderr == b"panic: key not found\r\n",
              f"missing key {flags}: {result!r}")
    return 2


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    modes = ((), ("-O2",), ("--no-wrappable-checks",))
    checks = CheckRunner(options.jobs)
    counts = checks.run([
        isolated(function, compiler, *flags, label=" ".join((function.__name__, *flags)))
        for function in (public_and_structure, missing_key)
        for flags in modes
    ])
    checks.run([isolated(ordered_constraints, compiler)])
    checks.finish()
    print(f"Passed {sum(counts)} public and private ordered-container native runs")


if __name__ == "__main__":
    main()