"""Check SlotTable storage, generation retirement and numeric limits."""

from __future__ import annotations

import argparse
from graphlib import CycleError, TopologicalSorter
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated
from test_backend import compile_command, compile_ok, invoke
from test_frontend import RunnerOptions, check, diagnostic_messages
from test_mir import functions


ROOT = Path(__file__).resolve().parents[1]
CONTAINERS = ROOT / "std" / "container"
PROBES = ROOT / "tools" / "run" / "slot_table_structure.aoo"
STORAGE = CONTAINERS / "slot_table.aoo"
MODES: tuple[tuple[str, ...], ...] = ((), ("-O2",), ("--no-wrappable-checks",))


def check_lookup_paths(source: Path, dump: Path) -> None:
    wanted = {"slotBlock", "slotOffset", "slotAt", "slotAtMut", "get", "getMut", "remove", "reserveSlot", "allocateBlock", "current", "release"}
    bodies = [
        body for body in functions(dump.read_bytes())
        if Path(body["file"]) == source and body["function"] in wanted
    ]
    observed = {body["function"] for body in bodies}
    check(observed == wanted, f"missing SlotTable MIR bodies: {wanted - observed}")
    for body in bodies:
        check(body["complete"], f"incomplete MIR for {body['function']}")
        graph = TopologicalSorter[int]()
        for index, block in enumerate(body["blocks"]):
            graph.add(index, *block["exit"]["edges"])
        try:
            tuple(graph.static_order())
        except CycleError as error:
            raise AssertionError(f"{body['function']} contains a traversal loop") from error


def check_structure(compiler: Path, cwd: Path, *flags: str) -> int:
    source = cwd / STORAGE.name
    source.write_bytes(STORAGE.read_bytes() + b"\n\n" + PROBES.read_bytes())
    siblings = tuple(path for path in sorted(CONTAINERS.glob("*.aoo")) if path != STORAGE)
    image = cwd / "slot_table_structure.exe"
    for name, code, stderr in (
        ("testSlotTableStructure", 42, b""),
        ("testSlotNumberExhaustion", 3, b"panic: slot number exhausted\r\n"),
        ("testSlotCapacityOverflow", 3, b"panic: slot block capacity overflow\r\n"),
    ):
        caller = f"import std:container:{name}; i32 main() => {name}();"
        dump = cwd / "slot_table_structure.jsonl"
        extra = ("--emit", f"mir={dump}") if name == "testSlotTableStructure" else ()
        compile_ok(compiler, cwd, "--no-std-module", "std:container", source, *siblings,
                   "--literal-code", caller, *flags, *extra, "--emit", f"exe={image}")
        result = invoke(image, cwd=cwd)
        check(result.returncode == code and not result.stdout and result.stderr == stderr,
              f"{name} {flags}: {result!r}")
        if extra:
            check_lookup_paths(source, dump)
    return 3


def check_conditional_subscripts(compiler: Path, cwd: Path) -> None:
    declarations = """
type Box<type T> {
    public T value;
    T* op[](self, usize index) if T != void => &self.value;
    T!* op[]!(self!, usize index) if T != void => &self.value!;
}
type Window<bool Enabled> {
    public u32[2] values;
    u32[] op[..](self, usize..usize span) if Enabled => self.values[span];
    u32![] op[..]!(self!, usize..usize span) if Enabled => self.values[span];
}
"""
    accepted = declarations + """
i32 main() {
    Box<u32>! box = {value = 10};
    box[0]! = 12;
    Window<true>! window = {values = [22, 0]};
    u32![] write = window[1..2];
    write[0]! = box[0];
    u32[] read = window[0..2];
    return (box[0] + read[0] + read[1] - 4) as i32;
}
"""
    image = cwd / "conditional_subscripts.exe"
    compile_ok(compiler, cwd, "--no-std", "--literal-code", accepted, "-o", image)
    run = invoke(image, cwd=cwd)
    check(run.returncode == 42 and not run.stdout and not run.stderr, repr(run))

    rejected = declarations + """
void use(Box<void>! box, Window<false>! window) {
    box[0];
    box[0]! = void;
    u32[] read = window[0..2];
    u32![] write = window[0..2];
}
"""
    result = compile_command(compiler, "--no-std", "--literal-code", rejected, "--emit", f"mir={cwd / 'rejected.jsonl'}", cwd=cwd)
    issues = tuple(issue[7] for issue, _ in diagnostic_messages(result))
    check(result.returncode == 1 and issues == ("type.declaration-condition",) * 4,
          result.stderr.decode(errors="replace"))
    print("Conditional non-generic subscripts and slices selected or rejected by their owner conditions")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    runner = CheckRunner(options.jobs)
    counts = runner.run(isolated(check_structure, compiler, *flags, label=str(flags)) for flags in MODES)
    runner.run([isolated(check_conditional_subscripts, compiler)])
    runner.finish()
    print(f"Passed {sum(counts)} SlotTable structure and boundary native runs")


if __name__ == "__main__":
    main()