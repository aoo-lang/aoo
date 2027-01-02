"""Exercise the common public contracts of the six associative containers."""

import argparse
from pathlib import Path
from subprocess import CompletedProcess

import check_process
from check_runner import DISABLE_UNUSED, CheckRunner, add_jobs, isolated
from test_frontend import check, diagnostics

ROOT = Path(__file__).resolve().parents[1]
RUN = ROOT / "tools/run"
MAPS = ("Map", "HashMap", "SortedMap")
SETS = ("Set", "HashSet", "SortedSet")
MODES = ((), ("-O2",), ("--no-wrappable-checks",))


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def compile_native(compiler: Path, directory: Path, arguments: tuple[str | Path, ...],
                   flags: tuple[str, ...]) -> CompletedProcess[bytes]:
    image = directory / "containers.exe"
    result = check_process.run([compiler, *DISABLE_UNUSED, *arguments, *flags, "--emit", f"exe={image}"],
                               cwd=directory, capture_output=True, timeout=150)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode(errors="replace"))
    return check_process.run([image], cwd=directory, capture_output=True, timeout=60)


def check_native(compiler: Path, directory: Path, name: str) -> None:
    for flags in MODES:
        result = compile_native(compiler, directory, (RUN / name,), flags)
        check(result.returncode == 0 and not result.stdout and not result.stderr,
              f"{name} {flags}: exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")
    print(f"{name}: passed in 3 native modes")


def check_subscript(compiler: Path, directory: Path, name: str) -> None:
    for access in ("println(values[17]);", "values[17] = 4;"):
        code = (f"import std:{{container:{name}, io:println}}; "
                f"i32 main() {{ {name}<u64, u32>! values = {name}<u64, u32>:new(); {access} return 0; }}")
        for flags in ((), ("-O2",)):
            result = compile_native(compiler, directory, ("--literal-code", code), flags)
            check(result.returncode != 0 and not result.stdout
                  and result.stderr.replace(b"\r\n", b"\n") == b"panic: key not found\n",
                  f"{name} {access} {flags}: exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")
    print(f"{name}: missing-key read and write both panic in default and -O2")


def check_capabilities(compiler: Path, directory: Path) -> None:
    source = """import std:container:{Entry, HashMap, HashSet, SortedMap, SortedSet};
void copyEntry(Entry<u64, u32> entry) { auto copied = dup entry; }
void editKey(Entry<u64, u32>! entry) { *entry.key() = 4; }
void editReadOnlyEntry(HashMap<u64, u32> map) { for auto entry in map { entry.value = 4; } }
void editSet(HashSet<u64>! set) { for auto! key in set! { key = 4; } }
void unorderedMap() { auto map = SortedMap<f64, u32>:new(); }
void unorderedSet() { auto set = SortedSet<f64>:new(); }
"""
    fixture = directory / "negative_container_capabilities.aoo"
    fixture.write_text(source, encoding="utf-8", newline="\n")
    result = check_process.run([compiler, fixture, "--emit", "mir"],
                               cwd=directory, capture_output=True, timeout=150)
    errors = [(Path(path).name, line, code) for path, line, _, _, _, code in diagnostics(result)]
    expected = ((2, "own.disabled-dup"), (3, "own.immutable"), (4, "own.immutable"),
                (5, "type.iterable"), (6, "type.constraint"), (7, "type.constraint"))
    check(sorted(errors) == [(fixture.name, line, code) for line, code in expected],
          f"expected {expected}, got {result.stderr.decode(errors='replace')}")

    mismatch = ("import std:container:HashMap; "
                "void unsupported(HashMap<u64, u32> values) { values.get(7usize); }")
    result = check_process.run([compiler, "--literal-code", mismatch, "--emit", "mir"],
                               cwd=directory, capture_output=True, timeout=150)
    comparison = [(Path(path).name, code) for path, _, _, _, _, code in diagnostics(result)]
    check(comparison == [("hash_map.aoo", "type.comparison")] and b"values.get(7usize)" in result.stderr,
          f"expected a comparison error for the unrelated query type, got {result.stderr!r}")
    print("Entry duplication, key writes, immutable iteration, unordered keys and incomparable queries are rejected")


def check_clone_rejection(compiler: Path, directory: Path) -> None:
    lines = [
        "import std:{Clone, Hash, Ordered, container:{Map, HashMap, SortedMap, Set, HashSet, SortedSet}};",
        "type Uncopyable { dup = void; public u32 id; bool op<(self, Uncopyable other) => self.id < other.id;",
        "    bool op==(self, Uncopyable other) => self.id == other.id;",
        "    trait Hash { u64 hash(self, u64 seed) => Hash:hash(self.id, seed); }",
        "    trait Ordered {}",
        "}",
    ]
    expected: list[tuple[int, str]] = []
    types = [f"{name}<u32, Uncopyable>" for name in MAPS] + [f"{name}<Uncopyable>" for name in SETS]
    for index, container in enumerate(types):
        lines.append(f"void method{index}({container} value) {{ auto copied = value.clone(); }}")
        expected.append((len(lines), "type.declaration-condition"))
        lines.append(f"void traitCall{index}({container} value) {{ auto copied = Clone:clone(value); }}")
        expected.append((len(lines), "type.trait-missing"))
    fixture = directory / "negative_container_clone.aoo"
    fixture.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    result = check_process.run([compiler, fixture, "--emit", "mir"],
                               cwd=directory, capture_output=True, timeout=150)
    errors = [(Path(path).name, line, code) for path, line, _, _, _, code in diagnostics(result)]
    check(sorted(errors) == [(fixture.name, line, code) for line, code in expected],
          f"expected unavailable clone methods and trait implementations, got {result.stderr.decode(errors='replace')}")
    print("Each container rejects clone() and Clone for a noncopyable element")


def check_void_subscript_rejection(compiler: Path, directory: Path) -> None:
    lines = [
        "import std:container:{Map, HashMap, SortedMap};",
        "void observe<type T>(T value) {}",
    ]
    for index, name in enumerate(MAPS):
        lines.append(f"void read{index}({name}<u64, void> map) {{ observe<void>(map[7]); }}")
        lines.append(f"void write{index}({name}<u64, void>! map) {{ map[7] = void; }}")
    fixture = directory / "negative_void_map_subscripts.aoo"
    fixture.write_text("\n".join(lines), encoding="utf-8", newline="\n")
    result = check_process.run([compiler, fixture, "--emit", "mir"],
                               cwd=directory, capture_output=True, timeout=150)
    errors = [(Path(path).name, line, code) for path, line, _, _, _, code in diagnostics(result)]
    expected = [(fixture.name, line, "type.declaration-condition") for line in range(3, 9)]
    check(sorted(errors) == expected and b"V != void" in result.stderr,
          f"expected six unavailable void-valued subscripts, got {result.stderr.decode(errors='replace')}")
    print("All three void-valued maps reject both read and write subscripts")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path, help="path to the built aoo executable")
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    compiler = options.executable.resolve()
    if not compiler.is_file():
        parser.error(f"executable not found: {compiler}")
    runner = CheckRunner(options.jobs)
    runner.run((
        isolated(check_native, compiler, "container_contracts.aoo", label="shared track"),
        isolated(check_native, compiler, "container_owned_keys.aoo", label="ownership and clone"),
        isolated(check_native, compiler, "container_cloning.aoo", label="nested Clone and explicit dup"),
        isolated(check_native, compiler, "container_void_maps.aoo", label="maps with void values"),
        *(isolated(check_subscript, compiler, name, label=f"{name} subscript") for name in MAPS),
        isolated(check_capabilities, compiler),
        isolated(check_clone_rejection, compiler),
        isolated(check_void_subscript_rejection, compiler),
    ))
    runner.finish()
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        raise SystemExit(130) from None