"""Check MIR control flow, ownership diagnostics and coverage of checked function bodies."""

from __future__ import annotations

import argparse
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import NotRequired, TypedDict, cast

from stage_schema import records
from test_annotations import TESTS, inputs_for
from test_frontend import check, diagnostics, run
from test_resolve import ROOT, STD, module_fixtures


class Options(argparse.Namespace):
    executable: Path


class Reference(TypedDict):
    index: int


class Fields(TypedDict):
    body: NotRequired[Reference | None]


class Node(TypedDict):
    kind: str
    fields: Fields


class Tree(TypedDict):
    decls: list[Node]


class Instance(TypedDict):
    id: int
    declaration: int
    statements: list[Reference]


class Types(TypedDict):
    file: str
    statements: list[Reference]
    instances: list[Instance]


class Local(TypedDict):
    name: str
    type: str


class Place(TypedDict):
    local: int
    type: str


class Input(TypedDict):
    place: Place


class Instruction(TypedDict):
    kind: str
    op: str
    place: Place
    begin: int
    inputs: list[Input]
    ifLive: NotRequired[bool]


class Exit(TypedDict):
    signature: NotRequired[str]
    kind: str
    op: str
    begin: int
    edges: list[int]
    inputs: list[Input]


class Block(TypedDict):
    instructions: list[Instruction]
    exit: Exit


class Function(TypedDict):
    file: str
    function: str
    decl: int
    instance: NotRequired[int]
    complete: bool
    result: str
    locals: list[Local]
    blocks: list[Block]


def functions(data: bytes) -> list[Function]:
    return [cast(Function, row) for row in records("mir", data)]


def probe(exe: Path, source: str, codes: tuple[str, ...] = ()) -> list[Function]:
    dump = run(exe, "--emit", "mir", "--literal-code", source)
    actual = tuple(row[-1] for row in diagnostics(dump))
    check(actual == codes and dump.returncode == int(bool(codes)), f"{source}\n{dump.stderr.decode()}")
    regular = run(exe, "--emit", "ir", "--literal-code", source)
    check(regular.returncode == dump.returncode and regular.stderr == dump.stderr, "native and MIR diagnostics differ")
    return functions(dump.stdout)


def focused(exe: Path) -> None:
    rows = probe(exe, "type Flag { bool op if(self) => true; } bool read(Flag x) => !x;")
    check({f["function"] for f in rows} == {"op if", "read"}, "missing condition operator body")
    reader = next(f for f in rows if f["function"] == "read")
    calls = [b["exit"] for b in reader["blocks"] if b["exit"]["kind"] == "call"]
    check(len(calls) == 1 and calls[0]["op"] == "operator" and calls[0].get("signature", "deferred") != "deferred",
          "testing a Flag requires a typed call to its condition operator")
    source = (
        "u8 add(u8 a, u8 b) => a + b; "
        "u8 calc(u8 a, u8 b) => #arith:wrapping(add(a, b) * a / b); "
        "u8 get(u8[2] a, usize i) => a[i]; "
        "u8[] view(u8[] a, usize i) => a[i..]; "
        "T id<type T>(T x) => x; u8 small() => id(2u8); u16 wide() => id(3u16);"
    )
    rows = probe(exe, source)
    check(all(f["complete"] for f in rows), "a typed probe lost information in lowering")
    for f in rows:
        exits = [b["exit"] for b in f["blocks"]]
        checks = {e["op"] for e in exits if e["kind"] == "check"}
        want = {"add": {"+"}, "calc": {"/"}, "get": {"index-bounds"}, "view": {"slice-bounds"}}.get(f["function"], set[str]())
        check(checks == want, f"{f['function']}: unexpected checks {checks}")
        for e in exits:
            if e["kind"] == "check":
                panic = exits[e["edges"][1]]
                check(panic["kind"] == "panic" and panic["begin"] == e["begin"], "wrong failure edge or location")
    check({f["result"] for f in rows if "instance" in f} == {"u8", "u16"}, "missing concrete instance")

    seq = "u8 first() => 1; u8 second() => 2; u8 pack(u8 a, u8 b := 5) => a; "
    f = probe(exe, seq + "u8 go() => pack(b := first(), a := second());")[-1]
    calls = [b["exit"] for b in f["blocks"] if b["exit"]["kind"] == "call"]
    body = seq + "u8 go() => pack(b := first(), a := second());"
    check([body[e["begin"]:].split("(")[0] for e in calls] == ["first", "second", "pack"], "named argument evaluation order")
    check(calls[-1]["op"] == "direct" and len(calls[-1]["inputs"]) == 2, "direct call should contain only its two arguments")
    check(calls[-1]["inputs"][0]["place"]["local"] > calls[-1]["inputs"][1]["place"]["local"], "argument slots were not reordered")
    probe(exe, seq + "u8 go() => pack(4);")

    prefix = "type Box { public u8 n; } "
    probe(exe, prefix + "void f(~Box x) { ~x; auto k = x.n; }", ("own.use-void",))
    probe(exe, prefix + "void f(bool b, ~Box x) { if b { ~x; } }", ("own.merge-state",))
    probe(exe, prefix + "void f(bool b, ~Box x) { if b { ~x; return; } auto k = x.n; }")
    probe(exe, prefix + "void f(~Box[2] a, usize i) { ~a[0]; auto k = a[i].n; }", ("own.use-partial",))
    probe(exe, prefix + "void f(~Box[2] a, usize i) { ~a[i]; }", ("own.dynamic-element-move",))
    probe(exe, prefix + "void f(~Box[2] a) { ~a[0]; ~a[1]; auto k = a; }", ("own.use-void",))
    probe(exe, prefix + "void f(~Box[4] a) { Box[4] v = [Box {n = 1}, ...a, Box {n = 2}]; auto left = a[0]; auto right = a[3]; auto middle = a[2]; }", ("own.use-void",))
    probe(exe, prefix + "void f(Box!* p) { ~*p; *p := Box {n = 1}; }")

    view = "type Pair { public Box first, second; } "
    probe(exe, prefix + view + "void f(Pair p) { auto {first} = p; }", ("own.not-owned",))
    probe(exe, prefix + view + "void f(~Pair p) { auto {first} = p; auto x = p.first; }", ("own.use-void",))
    probe(exe, prefix + "type Guard { public Box x; ~self {} } void f(~Guard g) { auto {x} = g; }", ("own.destructor-field",))
    probe(exe, prefix + "Box item {n = 2}; type Holder {public Box item;} Holder f() => Holder {item};", ("own.not-owned",))
    probe(exe, "void f(~u32*~>void numbers) { auto rest = in numbers; numbers(); }", ("own.use-void",))
    probe(exe, "void f(u32[4]! items) { for auto n in items { u32!* p = &n!; } }", ("own.immutable",))
    probe(exe, "type Inner { public u8* p; } type Outer { public Inner inner; } "
          "Outer clean(u8* external) { u8 n = 1; Outer! value {inner = {p = &n}}; value.inner.p = external; return value; }")
    probe(exe, "void f() { u8*?! target = void; { u8 n = 1; auto p = &target!; *p = &n; } }", ("own.pointer-escape",))
    probe(exe, "u8* f(u8* external) { u8 n = 1; u8*! value = &n; auto p = &value!; *p = external; return value; }")
    for field in ("first", "second"):
        probe(exe, f"type Pair {{ public u8* first, second; }} Pair f(u8* p) {{ u8 n = 1; "
              f"return Pair {{first = {'&n' if field == 'first' else 'p'}, second = {'&n' if field == 'second' else 'p'}}}; }}",
              ("own.pointer-escape",))
        capture = "[u8* p = &n] u8 (u8 z) { return *p; } as u8(u8)"
        plain = "[] u8 (u8 z) { return z; } as u8(u8)"
        first, second = (capture, plain) if field == "first" else (plain, capture)
        probe(exe, "type Callbacks { public u8(u8) first, second; } Callbacks make() { u8 n = 1; "
              f"return Callbacks {{first = {first}, second = {second}}}; }}", ("own.pointer-escape",))

    f = probe(exe, prefix + "void f(bool b, ~Box a, ~Box c) { if b { ~a; return; } }")[-1]
    drops = [[f["locals"][op["place"]["local"]]["name"] for op in block["instructions"] if op["kind"] == "destroy" and op["op"] == "remaining"]
             for block in f["blocks"] if block["exit"]["kind"] == "return"]
    check(["c"] in drops and ["c", "a"] in drops, "return cleanup destroyed the wrong bindings or used the wrong order")
    f = probe(exe, prefix + "bool inspect(Box x) => true; void use(bool c) { bool v = c && inspect(Box {n = 2}); }")[-1]
    guarded = [op for b in f["blocks"] for op in b["instructions"] if op.get("ifLive") and op["place"]["type"] == "Box"]
    check(len(guarded) == 1, "the conditional temporary must be destroyed once at the end of the statement")
    f = probe(exe, "enum E { A, B(u8) } u8 get(E e) => match e { A => 0; B(n) => n; };")[0]
    check(any(b["exit"]["kind"] == "switch" for b in f["blocks"]), "missing enum dispatch")
    f = probe(exe, "usize count(u8[] xs) { usize! n = 0; for auto x in xs { n += 1; if n == 3 { break; } } return n; }")[0]
    check(any(b["exit"]["op"] == "iterator-next" for b in f["blocks"]), "loop failed to advance its iterator")
    f = probe(exe, "[]u8(u8) identity = [] u8 (u8 x) => x;")[0]
    check(f["complete"] and "lambda" in f, "missing global lambda body")
    probe(exe, "void hole() {...}", ("parse.hole",))


def corpus(exe: Path, fixtures: Path) -> None:
    files = sorted([*TESTS.rglob("*.aoo"), *(ROOT / "examples").rglob("*.aoo")])
    checked = specializations = complete = 0
    for file in files:
        args: list[str | Path] = [*inputs_for(file), "--no-std", STD, fixtures]
        ast = run(exe, "--emit", "ast", file)
        tree = cast(Tree, records("ast", ast.stdout)[0])
        typed = run(exe, "--emit", "types", *args)
        sem = next(d for d in (cast(Types, row) for row in records("types", typed.stdout)) if Path(d["file"]) == file)
        mir = run(exe, "--emit", "mir", *args)
        check(mir.returncode in {0, 1} and b"[mir." not in mir.stderr, f"{file}: {mir.stderr.decode()}")
        rows = [f for f in functions(mir.stdout) if Path(f["file"]) == file]
        bodies = {s["index"] for s in sem["statements"]}
        expected = {i for i, node in enumerate(tree["decls"]) if node["kind"] in {"FunctionDecl", "OperatorDecl", "DestructorDecl"}
                    and (body := node["fields"].get("body")) and body["index"] in bodies}
        actual = {f["decl"] for f in rows if "instance" not in f and "lambda" not in f and "initializer" not in f}
        check(actual == expected, f"{file}: missing or extra checked bodies {expected ^ actual}")
        instances = {i["id"] for i in sem["instances"] if i["statements"]}
        emitted = {f["instance"] for f in rows if "instance" in f and "lambda" not in f}
        check(instances == emitted, f"{file}: missing or extra instantiations {instances ^ emitted}")
        checked += len(expected)
        specializations += len(instances)
        complete += sum(f["complete"] for f in rows)
    print(f"{len(files)} files, {checked} checked bodies, {specializations} concrete instances, {complete} complete MIR bodies.")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    options = parser.parse_args(namespace=Options())
    exe = options.executable.resolve()
    focused(exe)
    with TemporaryDirectory() as root:
        corpus(exe, module_fixtures(Path(root)))
    print("MIR control flow, validation and initialization probes passed.")


if __name__ == "__main__":
    main()