"""Exercise the ownership, failure and borrowing contracts of heap wrappers."""

from __future__ import annotations

import argparse
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated
from test_backend import allocation_shim, compile_ok, invoke
from test_frontend import RunnerOptions, check, diagnostic_messages


RUN = Path(__file__).resolve().parent / "run"
MODES: tuple[tuple[str, ...], ...] = ((), ("-O2",), ("--no-wrappable-checks",))
VALUE_TRAIT = "trait Value { u32 read(self); }\n"
NUMBER_TYPE = """\
type Number {
public:
    u32 n;
    trait Value { u32 read(self) => self.n; }
}
"""
FAILURE_PREFIX = (
    'import std:memory:{Box, Dyn, SharedPtr};\n'
    'import "C":failCaptureAllocation;\n'
    f"{VALUE_TRAIT}{NUMBER_TYPE}"
)


def check_native(compiler: Path, cwd: Path, *flags: str) -> int:
    image = cwd / "memory.exe"
    allocator = allocation_shim(cwd)
    compile_ok(compiler, cwd, RUN / "owning_memory.aoo", *allocator, *flags, "-o", image, timeout=120)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"{flags}: {result!r}")
    for expression in ("Box:adopt(1u32)", "Dyn<Value>:adopt(Number {n = 1})"):
        source = FAILURE_PREFIX + f"i32 main() {{ failCaptureAllocation(); auto value = {expression}; return 0; }}"
        compile_ok(compiler, cwd, *allocator, *flags, "--literal-code", source, "-o", image, timeout=120)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 3 and not result.stdout and result.stderr == b"panic: allocation failed\r\n",
              f"{expression} {flags}: {result!r}")

    source = FAILURE_PREFIX + """
type Owned {
    dup = void;
public:
    u32!* drops;
    ~self! { (*self.drops)++; }
}
i32 main() {
    u32! drops = 0;
    failCaptureAllocation();
    SharedPtr<Owned> shared = SharedPtr:adopt(Owned {drops = &drops!});
    if shared || shared.strongCount() != 0 || drops != 1 { return 1; }
    return 42;
}
"""
    compile_ok(compiler, cwd, *allocator, *flags, "--literal-code", source, "-o", image, timeout=120)
    result = invoke(image, cwd=cwd)
    check(result.returncode == 42 and not result.stdout and not result.stderr, f"SharedPtr {flags}: {result!r}")
    return 4


def check_invalid(compiler: Path, cwd: Path) -> None:
    dyn_trait = "import std:memory:Dyn;\n" + VALUE_TRAIT
    dyn_number = dyn_trait + NUMBER_TYPE
    cases = (
        ("import std:memory:Box;\n", "Box<u32> owner = Box:adopt(1u32); owner.getMut();", "own.immutable"),
        (dyn_number, "Dyn<Value> owner = Dyn<Value>:adopt(Number {n = 1}); owner.getMut();", "own.immutable"),
        (dyn_trait, "Dyn<Value>:adopt(1u32);", "type.constraint"),
        ("import std:Clone;\n" + dyn_number, "Dyn<Value> owner = Dyn<Value>:adopt(Number {n = 1}); Clone:clone(owner);", "type.trait-missing"),
    )
    for preamble, code, expected in cases:
        source = preamble + f"i32 main() {{ {code} return 0; }}"
        result = invoke(compiler, "--literal-code", source, "--emit", f"mir={cwd / 'negative.jsonl'}", cwd=cwd)
        issues = tuple(issue[7] for issue, _ in diagnostic_messages(result))
        check(result.returncode == 1 and issues == (expected,), result.stderr.decode(errors="replace"))
    print(f"Passed {len(cases)} ownership and trait diagnostics")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    runner = CheckRunner(options.jobs)
    counts = runner.run(isolated(check_native, compiler, *flags, label=f"owning memory {flags}") for flags in MODES)
    runner.run([isolated(check_invalid, compiler)])
    runner.finish()
    print(f"Passed {sum(counts)} owning-memory native runs")


if __name__ == "__main__":
    main()