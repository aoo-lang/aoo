"""Check iterator adapters, typed pack expansion and discovered iterator implementations."""

from __future__ import annotations

import argparse
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated
from test_backend import compile_ok, invoke
from test_frontend import RunnerOptions, check, diagnostic_messages
from test_mir import functions


TOOLS = Path(__file__).resolve().parent
RUN = TOOLS / "run"
STEP = TOOLS / "fixtures" / "std" / "iterator.aoo"
MODES: tuple[tuple[str, ...], ...] = ((), ("-O2",), ("--no-wrappable-checks",))


def check_native(compiler: Path, cwd: Path, *flags: str) -> int:
    image = cwd / "iterators.exe"
    dump = cwd / "iterators.jsonl"
    for name, inputs in (
        ("iterator_adapters.aoo", ()),
        ("iterator_empty_yields.aoo", ()),
        ("mixed_pack_types.aoo", ("--no-std",)),
        ("iterator_generated_types.aoo", ("--no-std", STEP)),
    ):
        compile_ok(compiler, cwd, RUN / name, *inputs, *flags, "--emit", f"mir={dump}", "--emit", f"exe={image}", timeout=120)
        result = invoke(image, cwd=cwd)
        check(result.returncode == 42 and not result.stdout and not result.stderr, f"{name} {flags}: {result!r}")
        bodies = functions(dump.read_bytes())
        check(bodies and all(body["complete"] for body in bodies), f"{name} contained an incomplete MIR body")
    return 4


def check_generated_trait(compiler: Path, cwd: Path) -> None:
    source = """
type Indexed<type Y> { public Y item; }
trait Transform<type Y, type R> {
    Indexed<Y>~>R widen(~self);
    void exercise(~self) if Y == u8;
}
trait Transform<Y, R> in type Y~>type R {
    Indexed<Y>~>R widen(~self) {
        for {
            Y item = self() else match { Returned(final) { return final; } };
            yield {item = item};
        }
    }
    void exercise(~self) { self.widen().check(); }
}
trait Discovered<type Y, type R> { u32 check(self) if Y == Indexed<u8>; }
trait Discovered<Y, R> in type Y~>type R { u16 check(self) => 42; }
u8~>void source() { yield 42; }
i32 main() { auto original = source(); return 0; }
"""
    overlap = """
trait Overlap {}
trait Overlap in type Y~>type R if Y == Indexed<u8> {}
trait Overlap in type Y~>type R if Y != u8 {}
"""
    only_overlap = "\n".join(line for line in source.splitlines() if not line.startswith("trait Discovered"))
    conflicting = only_overlap.replace("self.widen().check();", "auto next = self.widen(); bool _exists = Overlap in type(next);") + overlap
    for text, expected in ((source, "type.trait-signature"), (conflicting, "type.duplicate-implementation")):
        result = invoke(compiler, "--no-std", STEP, "--literal-code", text, "--emit", f"mir={cwd / 'negative.jsonl'}", cwd=cwd)
        issues = tuple(issue[7] for issue, _ in diagnostic_messages(result))
        check(result.returncode == 1 and issues == (expected,), result.stderr.decode(errors="replace"))
    print("Passed 2 diagnostics for implementations of newly discovered iterator types")


def check_zero_size_collection(compiler: Path, cwd: Path) -> None:
    for declaration, element, expression in (("", "void", ""), ("type Empty {} ", "Empty", "{}")):
        source = (
            f"import std:iterator:Iterator; {declaration}"
            f"{element}~>void source() {{ yield {expression}; }} "
            "i32 main() { source().toArray(); return 0; }"
        )
        result = invoke(compiler, "--literal-code", source, "--emit", f"mir={cwd / 'negative.jsonl'}", cwd=cwd)
        issues = tuple(issue[7] for issue, _ in diagnostic_messages(result))
        check(result.returncode == 1 and issues == ("type.declaration-condition",), result.stderr.decode(errors="replace"))
    print("Passed two declaration-condition rejections for collection of zero-size elements")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    runner = CheckRunner(options.jobs)
    counts = runner.run(isolated(check_native, compiler, *flags, label=str(flags)) for flags in MODES)
    runner.run([isolated(check_generated_trait, compiler), isolated(check_zero_size_collection, compiler)])
    runner.finish()
    print(f"Passed {sum(counts)} iterator-adapter and compiler native runs")


if __name__ == "__main__":
    main()