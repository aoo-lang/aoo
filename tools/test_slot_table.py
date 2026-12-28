"""Verify the public SlotTable and SlotHandle contracts."""

import argparse
from pathlib import Path
from subprocess import CompletedProcess

import check_process
from check_runner import CheckRunner, add_jobs, isolated
from test_frontend import check, diagnostics

ROOT = Path(__file__).resolve().parents[1]
RUN = ROOT / "tools/run"
MODES = ((), ("-O2",), ("--no-wrappable-checks",))


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def native(compiler: Path, directory: Path, inputs: tuple[Path | str, ...],
           flags: tuple[str, ...]) -> CompletedProcess[bytes]:
    binary = directory / "slot_table.exe"
    result = check_process.run([compiler, *inputs, *flags, "--emit", f"exe={binary}"],
                               cwd=directory, capture_output=True, timeout=150)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode(errors="replace"))
    return check_process.run([binary], cwd=directory, capture_output=True, timeout=60)


def check_public_contract(compiler: Path, directory: Path) -> None:
    for flags in MODES:
        result = native(compiler, directory, (RUN / "slot_table.aoo",), flags)
        check(result.returncode == 0 and not result.stdout and not result.stderr,
              f"{flags}: SlotTable program exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")
    print("SlotTable and SlotHandle public contracts: 3 passing native modes")


def check_invalid_subscripts(compiler: Path, directory: Path, scenario: str) -> None:
    readers = f"{scenario}Read"
    writers = f"{scenario}Write"
    snippets = ((readers, f"return {readers}();"), (writers, f"{writers}(); return 0;"))
    for entry, body in snippets:
        code = f"import slot_table_panics:{entry}; i32 main() {{ {body} }}"
        inputs = (RUN / "slot_table_panics.aoo", "--literal-code", code)
        for flags in ((), ("-O2",)):
            result = native(compiler, directory, inputs, flags)
            check(result.returncode != 0 and not result.stdout
                  and result.stderr.replace(b"\r\n", b"\n") == b"panic: invalid slot handle\n",
                  f"{entry} {flags}: exit {result.returncode}, stdout {result.stdout!r}, stderr {result.stderr!r}")
    print(f"{scenario}: read and write subscripts panic in default and -O2")


def check_rejections(compiler: Path, directory: Path) -> None:
    source = """import std:{Clone, container:{SlotHandle, SlotTable}};
type Enemies {}
type Friends {}
type Uncopyable { dup = void; public u32 value; }
void observe<type T>(T value) {}
void wrongGet(SlotTable<u32, Enemies> table, SlotHandle<Friends> handle) { table.get(handle); }
void wrongGetMut(SlotTable<u32, Enemies>! table, SlotHandle<Friends> handle) { table.getMut(handle); }
void wrongRemove(SlotTable<u32, Enemies>! table, SlotHandle<Friends> handle) { table.remove(handle); }
u32 wrongRead(SlotTable<u32, Enemies> table, SlotHandle<Friends> handle) => table[handle];
void wrongWrite(SlotTable<u32, Enemies>! table, SlotHandle<Friends> handle) { table[handle] = 1; }
bool wrongCompare(SlotHandle<Enemies> enemy, SlotHandle<Friends> friend) => enemy == friend;
void wrongInsertWith(SlotTable<u32, Enemies>! table) { table.insertWith([] u32 (SlotHandle<Friends> handle) => 1); }
void cloneByMethod(SlotTable<Uncopyable> table) { auto result = table.clone(); }
void cloneByTrait(SlotTable<Uncopyable> table) { auto result = Clone:clone(table); }
void readVoid(SlotTable<void> table, SlotHandle<void> handle) { observe<void>(table[handle]); }
void writeVoid(SlotTable<void>! table, SlotHandle<void> handle) { table[handle] = void; }
void iterateVoid(SlotTable<void>! table) { for void in table! {} }
"""
    fixture = directory / "negative_slot_table.aoo"
    fixture.write_text(source, encoding="utf-8", newline="\n")
    result = check_process.run([compiler, fixture, "--emit", "mir"],
                               cwd=directory, capture_output=True, timeout=150)
    errors = [(Path(path).name, line, code) for path, line, _, _, _, code in diagnostics(result)]
    expected = (
        (6, "type.mismatch"),
        (7, "type.mismatch"),
        (8, "type.mismatch"),
        (9, "type.mismatch"),
        (10, "type.mismatch"),
        (11, "type.comparison"),
        (12, "type.declaration-condition"),
        (13, "type.declaration-condition"),
        (14, "type.trait-missing"),
        (15, "type.declaration-condition"),
        (16, "type.declaration-condition"),
        (17, "type.declaration-condition"),
    )
    check(sorted(errors) == [(fixture.name, line, code) for line, code in expected],
          f"expected {expected}, got {result.stderr.decode(errors='replace')}")
    print("Wrong tags, unavailable clone operations, void-valued subscripts and mutable void iteration are rejected")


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
        isolated(check_public_contract, compiler),
        *(isolated(check_invalid_subscripts, compiler, scenario, label=f"{scenario} subscripts")
          for scenario in ("removed", "cleared", "default")),
        isolated(check_rejections, compiler),
    ))
    runner.finish()
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        raise SystemExit(130) from None