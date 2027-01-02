"""Check MIR control flow, ownership diagnostics and coverage of checked function bodies."""

from __future__ import annotations

import argparse
from pathlib import Path
from subprocess import CompletedProcess
from tempfile import TemporaryDirectory
from typing import NotRequired, TypedDict, cast

from check_runner import CheckRunner, add_jobs, isolated, task
from stage_schema import records
from test_annotations import TESTS, inputs_for
from test_frontend import check, diagnostic_messages, diagnostics, run
from test_grouped_calls import grouped_call_mir
from test_resolve import ROOT, module_fixtures, standard_fixtures


class Options(argparse.Namespace):
    executable: Path
    jobs: int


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


class Comparison(TypedDict):
    begin: int
    target: NotRequired[Reference]
    instance: NotRequired[int]
    comparisonReversed: NotRequired[bool]
    equalityTarget: NotRequired[Reference]
    equalityInstance: NotRequired[int]
    equalityReversed: NotRequired[bool]


class Types(TypedDict):
    file: str
    statements: list[Reference]
    instances: list[Instance]
    expressions: list[Comparison]


class Local(TypedDict):
    name: str
    type: str


class Projection(TypedDict):
    kind: str
    name: NotRequired[str]
    dispatchSlot: NotRequired[int]
    dispatchComponent: NotRequired[int]


class Place(TypedDict):
    local: int
    type: str
    path: list[Projection]


class Input(TypedDict):
    access: str
    place: Place


class DestructionPart(TypedDict):
    live: bool
    path: list[str]


class Instruction(TypedDict):
    kind: str
    op: str
    place: Place
    begin: int
    inputs: list[Input]
    ifLive: NotRequired[bool]
    parts: NotRequired[list[DestructionPart]]
    instance: NotRequired[int]


class Exit(TypedDict):
    signature: NotRequired[str]
    target: NotRequired[CallTarget]
    instance: NotRequired[int]
    kind: str
    op: str
    begin: int
    edges: list[int]
    inputs: list[Input]
    suspendedLocals: NotRequired[list[int]]
    dispatchSlot: NotRequired[int]
    dispatchComponent: NotRequired[int]


class CallTarget(TypedDict):
    decl: int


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
    generatorReturn: NotRequired[str]
    locals: list[Local]
    blocks: list[Block]


def functions(data: bytes) -> list[Function]:
    return [cast(Function, row) for row in records("mir", data)]


def probe(exe: Path, source: str, codes: tuple[str, ...] = (), *inputs: Path) -> list[Function]:
    dump = run(exe, "--emit", "mir", "--literal-code", source, *inputs)
    actual = tuple(row[-1] for row in diagnostics(dump))
    check(actual == codes and dump.returncode == int(bool(codes)), f"{source}\n{dump.stderr.decode()}")
    regular = run(exe, "--emit", "ir", "--literal-code", source, *inputs)
    check(regular.returncode == dump.returncode and regular.stderr == dump.stderr, "native and MIR diagnostics differ")
    return functions(dump.stdout)


def string_literal_instances(exe: Path) -> None:
    source = ('void show<type T>(T value) {} '
              'void use() { show("a"); show("bb"); show("ccc"); }')
    bodies = probe(exe, source)
    specialization, = [body for body in bodies if body["function"] == "show" and "instance" in body]
    caller, = [body for body in bodies if body["function"] == "use"]
    calls = [block["exit"] for block in caller["blocks"] if block["exit"]["kind"] == "call"]
    check(specialization["complete"] and any(local["name"] == "value" and local["type"] == "u8[]" for local in specialization["locals"])
          and len(calls) == 3 and all(call.get("instance") == specialization["instance"] for call in calls), repr(calls))


def packed_callables(exe: Path) -> None:
    source = ("usize n<type... Ts>(Ts... args) => args:len; usize s(u8... args) => args:len; "
              "usize use() { []usize() empty = n<>; []usize(u8,bool) written = n<u8,bool>; "
              "[]usize(u8,bool) inferred = n; []usize(u8,u8) mono = s; "
              "return empty() + written(1,true) + inferred(2,false) + mono(3,4); }")
    bodies = probe(exe, source)
    check(all(body["complete"] for body in bodies), "a pack function value has incomplete MIR")
    caller, = (body for body in bodies if body["function"] == "use")
    exits = [block["exit"] for block in caller["blocks"] if block["exit"]["kind"] == "call"]
    check([exit["op"] for exit in exits] == ["invoke"] * 4, repr(exits))

    incompatible = "usize n(u8... args) => args:len; void use() { []usize(bool) wrong = n; }"
    probe(exe, incompatible, ("type.callable-signature",))

    indexed = "Ts[0] first<type... Ts>(Ts... args) => dup args[0]; "
    bodies = probe(exe, indexed + "u32 use() { []u32(u32,bool) f = first; return f(4u32,true); }")
    check(all(body["complete"] for body in bodies), "an inferred pack-indexed callable result lost its MIR")
    probe(exe, indexed + "void use() { []bool(u32,bool) f = first; }", ("type.callable-signature",))


def pack_access_overlap(exe: Path) -> None:
    for parameters, loop, arguments in (
        ("u8! a, u8! b", "auto! item in values!", "item!, values[0]!"),
        ("u8! a, u8 b", "auto item in values", "values[0]!, item"),
    ):
        probe(exe, f"void take({parameters}) {{}} void through(u8!... values) {{ for {loop} {{ take({arguments}); }} }} "
              "void use() { u8! byte = 1; through(byte!); }", ("own.access-overlap",))


def statement_if(exe: Path) -> None:
    void_unrelated = " void unrelated() {}"
    for condition in ("true", "false"):
        for extra in ("", void_unrelated, " u8 unrelated() => 2;"):
            source = f"i32 main() {{ if {condition} {{ return 1; }} else {{ return 0; }} }}{extra}"
            std_modes = (False, True) if extra == void_unrelated else (False,)
            for shipped_std in std_modes:
                dump = run(exe, "--emit", "mir", "--literal-code", source, shipped_std=shipped_std)
                context = f"{source} (standard library: {shipped_std})"
                warning = [(m[6], m[7], int(m[3]), message) for m, message in diagnostic_messages(dump)]
                discarded = "return 0" if condition == "true" else "return 1"
                check(dump.returncode == 0 and warning == [
                    ("warning", "flow.unreachable", source.index(discarded) + 1,
                     f"Unreachable code. The condition is always {condition}.")
                ], f"{context}: {dump.stderr.decode()}")
                main, = (fn for fn in functions(dump.stdout) if fn["file"] == "<literal-code>" and fn["function"] == "main")
                locals_types = {local["type"] for local in main["locals"]}
                check(main["complete"] and "void" in locals_types and "deferred" not in locals_types,
                      f"{context}: {main['locals']}")
                ir = run(exe, "--emit", "ir", "--literal-code", source, shipped_std=shipped_std)
                check(ir.returncode == 0 and ir.stderr == dump.stderr and b"@main(" in ir.stdout, f"{context}: {ir.stderr.decode()}")

    value = probe(exe, "i32 main() { bool flag = false; return if (flag) { break 1; } else 0; }")
    main, = (fn for fn in value if fn["function"] == "main")
    check(main["complete"] and main["result"] == "i32" and all(local["type"] != "deferred" for local in main["locals"]),
          repr(main["locals"]))
    probe(exe, "i32 main() { if 2 { return 1; } else { return 0; } }", ("type.condition",))
    probe(exe, "i32 main() { if true { return missing; } else { return 0; } }", ("type.unknown-name",))


def self_assignments(exe: Path) -> None:
    def messages(result: CompletedProcess[bytes]) -> list[tuple[int, int, str, str]]:
        return [(int(m[2]), int(m[3]), m[6], m[7]) for m, _ in diagnostic_messages(result)]

    def verify(source: str, expected: list[tuple[int, int, str, str]]) -> list[Function]:
        result = run(exe, "--emit", "mir", "--literal-code", source)
        check(sorted(messages(result)) == sorted(expected) and result.returncode == int(any(m[2] == "error" for m in expected)),
              f"{source}\n{result.stderr.decode()}")
        return functions(result.stdout)

    def at(line: int, column: int, code: str) -> tuple[int, int, str, str]:
        return (line, column, "warning" if code in {"own.self-assignment", "flow.unreachable"} else "error", code)

    immutable = "own.immutable"
    warning = "own.self-assignment"
    voided = "own.use-void"
    result = run(exe, "--emit", "mir", TESTS / "expressions/assignment.aoo")
    selected = [m for m in messages(result) if m[0] >= 41 or m[3] == warning]
    check(result.returncode == 1 and selected == [at(10, 5, warning), at(41, 5, immutable), at(43, 5, immutable),
                                                 at(45, 5, voided), at(48, 5, warning), at(73, 5, immutable)], result.stderr.decode())

    views = "void f(u8 x, u8! y) {\n    x = x;\n    (y) = (y);\n}"
    body = verify(views, [at(2, 5, immutable), at(3, 5, warning)])[0]
    offset = views.index("(y)")
    ops = [op for b in body["blocks"] for op in b["instructions"]
           if op["begin"] == offset and op["place"]["type"] != "void"]
    check([(op["kind"], op["op"]) for op in ops] == [("observe", "self-assignment")], repr(ops))
    op = ops[0]
    check(op["inputs"] == [{"access": "read", "place": op["place"]}]
          and body["locals"][op["place"]["local"]]["name"] == "y", repr(op))

    verify("u8 frozen = 1; u8! writable = 2;\nvoid f() {\n    frozen = (frozen);\n    writable = writable;\n}",
           [at(3, 5, immutable), at(4, 5, warning)])
    verify("void f() {\n    auto frozen = [u8 n = 1] u8 () {\n        n = n;\n        return n;\n    };\n"
           "    auto! writable = [u8! n = 1] u8 () {\n        (n) = n;\n        return n;\n    };\n}",
           [at(3, 9, immutable), at(7, 9, warning)])
    verify("void immutable<type T>(T x) { x = x; }\nvoid writable<type T>(T! x) { x = x; }\n"
           "void use() { immutable(1u8); immutable(1u16); writable(1u8); writable(1u16); }",
           [at(1, 31, immutable), at(2, 31, warning)])
    verify("void f<type T>(T x) { return; x = x; }\nvoid g() { f(1u8); f(1u16); }",
           [at(1, 31, "flow.unreachable"), at(1, 31, immutable)])
    verify("void f() {\n    u8! x = 1;\n    return;\n    x = x;\n    ~x;\n    x = x;\n}",
           [at(4, 5, "flow.unreachable"), at(4, 5, warning), at(6, 5, voided)])
    verify("void f(bool again) {\n    u8! x = 1;\n    for {\n        x = x;\n        if again { continue; }\n        break;\n    }\n}",
           [at(4, 9, warning)])
    verify("void f(u8[2]! x) {\n    for auto y in x {\n        x = x;\n    }\n}", [at(3, 9, "own.loop-overlap")])
    verify("u8* f() {\n    u8 n = 1;\n    u8*! p = &n;\n    p = p;\n    return p;\n}",
           [at(4, 5, warning), at(5, 5, "own.pointer-escape")])
    verify("void f() {\n    u8 x = 1;\n    ~x;\n    x = x;\n    x = 2;\n    auto y = x;\n    u8! w = 1;\n    ~w;\n    w = w;\n}",
           [at(4, 5, voided), at(9, 5, voided)])
    verify("type Box { public u8 x, y; }\nvoid f() {\n    Box! x = {x = 1, y = 2};\n    ~x.x;\n    x = x;\n}",
           [at(5, 5, "own.use-partial")])

    verify("type Box { public u8 x; }\n"
           "void f(Box box, Box! writable, u8[2] a, u8[2]! b, u8* p, u8!* q) {\n"
           "    box.x = box.x;\n    a[0] = a[0];\n    *p = *p;\n"
           "    writable.x = writable.x;\n    b[0] = b[0];\n    *q = *q;\n    u8! n = 1;\n    n = dup n;\n    n := n;\n}",
           [at(3, 5, immutable), at(4, 5, immutable), at(5, 5, immutable),
            at(11, 5, "own.transfer-place"), at(11, 5, "own.transfer-live")])


def unreachable(exe: Path) -> None:
    def verify(source: str, errors: tuple[str, ...] = (), warnings: int = 1, *, never: bool = False) -> list[Function]:
        result = run(exe, "--emit", "mir", "--literal-code", source)
        actual = [(m[6], m[7]) for m, _ in diagnostic_messages(result)]
        expected = ["flow.unreachable"] * warnings + ["flow.never-returns"] * never
        check([code for level, code in actual if level == "warning"] == expected,
              f"{source}\n{result.stderr.decode()}")
        check(tuple(d[-1] for d in diagnostics(result)) == errors, f"{source}\n{result.stderr.decode()}")
        return functions(result.stdout)

    dead = "u8 a = 123; a = 1;"
    immutable = ("own.immutable",)
    verify(f"bool f() {{ return true; {dead} missing = 1; }}", ("type.unknown-name", "own.immutable"))
    verify(f"void f() {{ for {{ break; {dead} }} }}", immutable)
    verify(f"void f(bool b) {{ for {{ if b {{ break; }} continue; {dead} }} }}", immutable)
    verify(f"^ stop() {{ for {{}} }} void f() {{ stop(); {dead} }}", immutable, never=True)
    source = "^ stop() { for {} } i32 f(bool flag) { if flag { return (1 / 0) + stop(); } return 2; }"
    exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, "1 / 0", "type.literal-zero")
    verify(f"void f(bool b) {{ if b {{ return; }} else {{ return; }} {dead} }}", immutable)
    verify(f"enum E {{ A, B }} void f(E e) {{ match e {{ A {{ return; }} B {{ return; }} }}; {dead} }}", immutable)
    verify("void f(u8 x) { return; x = 2; }", immutable)
    verify("void f() { return; u8 a = 1; ~a; a = 2; }")
    verify("void f() { u8 a = 1; ~a; return; a = 2; }")
    verify("void f() { u8 a = 1; ~a; return; { return; a = 2; } }")
    verify("void f() { u8 a = 1; ~a; a = 2; return; a = 3; }", immutable)
    verify("void f() { u8 a = 1; ~a; return; a = 2; return; a = 3; }", immutable)
    verify("void f(bool b) { u8 a = 1; if b { ~a; return; a = 2; } else { return; a = 2; } }", immutable, 2)
    verify("void f(bool b) { u8 a = 1; if b { ~a; return; } else { return; } a = 2; }")
    verify("void f(bool b) { u8 a = 1; if b { return; } else { return; } a = 2; }", immutable)
    verify("void f() { return; u8 a = 1; ~a; u8 b = a; }", ("own.use-void",))
    verify("void f() { return; return; { return; u8 x = 1; } }")
    verify("void f(bool b) { if b { return; } u8 x = 1; }", warnings=0)
    verify("void f() { for { break; } u8 x = 1; }", warnings=0)
    verify(f"void f() {{ if false {{ return; {dead} missing = 1; }} }}")
    verify(f"void f<type T>(T x) {{ return; {dead} }}", immutable)
    verify(f"void f<type T>(T x) {{ return; {dead} }} void g() {{ f(1u8); }}", immutable)
    verify("u8 f<type T>(T x) { if T == u8 { return 1; } return 2; } void g() { f(1u8); f(1u16); }", warnings=0)
    verify("void f<type T>(T x) { if true { return; } u8 n = 1; } void g() { f(1u8); f(1u16); }")
    verify("void f<type T>(T x) { if T == u8 { return; } return; u8 n = 1; } void g() { f(1u8); f(1u16); }")
    verify("trait E {} trait D { u8 f(self) { if E in self { return 1; } return 2; } } "
           "type X { trait E {} trait D {} } type Y { trait D {} }", warnings=0)
    body = verify("i32 main() { return 42; u8! unused = 1; unused = 2; }")[0]
    check(body["complete"] and all(local["name"] != "unused" for local in body["locals"]),
          "diagnostic-only locals escaped into executable MIR")


def generic_bodies(exe: Path) -> None:
    def verify(source: str, *expected: str, sites: tuple[int, ...] = (),
               inputs: tuple[Path, ...] = ()) -> list[Function]:
        result = run(exe, "--emit", "mir", "--literal-code", source, *inputs)
        actual = [(match[7], int(match[3]) - 1) for match, _ in diagnostic_messages(result)]
        check([code for code, _ in actual] == list(expected), f"{source}\n{result.stderr.decode()}")
        if sites:
            check(tuple(site for _, site in actual) == sites, repr(actual))
        diagnostics(result)
        return functions(result.stdout)

    unknown, immutable, unreachable = "type.unknown-name", "own.immutable", "flow.unreachable"
    verify("^ stop(bool b) { if b { return 1; } else for {} }", "type.noreturn")
    verify("^ stop() { return; }", "type.noreturn")
    verify("^ stop() { for {} } ^ other() { return stop(); }")
    body = "void f<type T>(T x) { return; u8 n = 1; n = 2; missing = 3; }"
    for suffix in ("", " void g() { f(1u8); }", " void g() { f(1u8); f(true); f(3u32); }"):
        verify(body + suffix, unreachable, unknown, immutable)
    body = "void f<type T>() { return; u8 n = 1; n = 2; missing = 3; }"
    for count in (0, 1, 100):
        calls = " ".join(f"f<u8[{size}]>();" for size in range(1, count + 1))
        rows = verify(body + (f" void g() {{ {calls} }}" if count else ""),
                      unreachable, unknown, immutable,
                      sites=(body.index("u8 n"), body.index("missing"), body.index("n = 2")))
        generic_rows = [row for row in rows if row["function"] == "f"]
        check(all("instance" in row for row in generic_rows), "f emitted a non-specialized body")
        instances = {row["instance"] for row in generic_rows if "instance" in row}
        check(len(instances) == len(generic_rows) == count,
              f"expected {count} distinct f instances, got {len(instances)} in {len(generic_rows)} bodies")
    pointer = "void f<type T>(T*? ptr) { auto p = ptr??; }"
    for calls in ("", "f(p);", "f(p); f(q);"):
        verify(pointer + (f" void g(u8*? p, u16*? q) {{ {calls} }}" if calls else ""))
    reassign = "void f<type T>(T*? ptr, T*? q) { auto p = ptr??; ptr = q; }"
    verify(reassign, immutable, sites=(reassign.index("ptr = q"),))
    verify(reassign + " void g(u8*? p, u8*? q) { f(p, q); }", immutable,
           sites=(reassign.index("ptr = q"),))
    missing_operand = "void f<type T>() { auto p = missing??; }"
    verify(missing_operand, unknown, sites=(missing_operand.index("missing"),))
    for declared in ("u8", "auto", "Other"):
        wrong = f"enum E {{ Red }} enum Other {{ Blue }} void f<type T>(T x) {{ {declared} n = Red; }}"
        for calls in ("", " void g() { f(1u8); }", " void g() { f(1u8); f(true); }"):
            verify(wrong + calls, unknown, sites=(wrong.rindex("Red"),))
    dependent = "enum E { Red } T f<type T>(T x) => Red;"
    for calls in ("", " void g() { f(E:Red); }", " void g() { f(E:Red); f(1u8); }"):
        verify(dependent + calls, unknown, sites=(dependent.rindex("Red"),))
    compare_enum = "enum E { Red } bool f<type T>(T x, E e) => e == Red;"
    verify(compare_enum)
    verify(compare_enum + " bool use(E e) => f(true, e);")
    verify("enum E { Red } void paint(E e) {} void f<type T>(T x) { paint(Red); } void g() { f(true); }")
    uses = "enum E { Red } void use(u8 n) {} "
    for expression in ("bool n = !Red;", "auto y = Red + 1u8;", "auto y = Red && true;",
                       "auto y = Red.len();", "auto y = Red[0];", "if !Red {}",
                       "auto y = ~Red;", "use(Red);", "u8! n = 0; n = Red;"):
        definition = uses + f"void f<type T>() {{ {expression} }}"
        for calls in ("", " void g() { f<u8>(); f<u16>(); }"):
            verify(definition + calls, unknown, sites=(definition.rindex("Red"),))
    assignment = uses + "void f<type T>() { u8 n = 0; n = Red; }"
    verify(assignment, unknown, immutable, sites=(assignment.rindex("Red"), assignment.index("n = Red")))
    verify(uses + "void f<type T>() { if (false) { use(Red); } } void g() { f<u8>(); }", unreachable)
    verify(uses + "void f<type T>() { if T == u8 { use(Red); } } void g() { f<u16>(); }")
    verify("enum E { Red } void pick<type T>(T first, T second) {} "
           "void f<type T>() { pick(E:Red, Red); } void g() { f<u8>(); }")
    named = "enum E { Red } void use(u8 n, E value) {} "
    valid = named + "void f<type T>() { use(value:=Red,n:=1); } void g() { f<u8>(); }"
    verify(valid)
    wrong = named + "void f<type T>() { use(value:=Red,n:=Red); }"
    verify(wrong + " void g() { f<u8>(); f<u16>(); }", unknown, sites=(wrong.rindex("Red"),))
    with TemporaryDirectory(dir=exe.parent) as folder:
        other = Path(folder) / "palette.aoo"
        other.write_bytes(b"module palette; export enum E { Red }")
        wrong = "void f<type T>(T x) { u8 n = Red; }"
        verify(wrong, unknown, sites=(wrong.index("Red"),), inputs=(other,))
        other.write_bytes(b"module palette; export enum E { Red } export void use(u8 n, E value) {}")
        imported = "import palette:use; void f<type T>() { use(value:=Red,n:=1); } void g() { f<u8>(); }"
        verify(imported, inputs=(other,))
        imported = imported.replace("n:=1", "n:=Red")
        verify(imported, unknown, sites=(imported.rindex("Red"),), inputs=(other,))
        other.write_bytes(b"module flags; export bool off = false;")
        verify("import flags:off; void f<type T>() if off { missing(); }", inputs=(other,))
    for tail in ("if b {} else if true {} else { missing(); }",
                 "u8 n = if (b) 1 else if (true) 2 else missing();"):
        runtime = f"void f<type T>(T x, bool b) {{ {tail} }}"
        for calls in ("", " void g() { f(1u8, true); }", " void g() { f(1u8, true); f(1u16, false); }"):
            verify(runtime + calls, unknown, sites=(runtime.index("missing"),))
    verify("void f<type T>(T x, bool b) { if b {} else { if true {} else { missing(); } } }", unreachable)
    for guard in ("(1 == 2)", "off"):
        body = ("bool off = false; " if guard == "off" else "") + f"void f<type T>(T x) if {guard} {{ missing(); }}"
        verify(body)
        caller = body + " void g() { f(1u8); }"
        verify(caller, "type.declaration-condition", sites=(caller.index("f(1u8)"),))
    for head in ("(1 == 1)", "(true && true)", "p"):
        body = ("bool p = 1 == 1; " if head == "p" else "") + f"if {head} {{ missing(); }}"
        active = f"void f<type T>(T x) {{ {body} }}"
        verify(active, unknown, sites=(active.index("missing"),))
        verify(active + " void g() { f(1u8); f(true); }", unknown, sites=(active.index("missing"),))
    verify("void f<type T>(T x) { u8 n = 1; ~n; n = 2; n = 3; }", immutable)
    verify("void f<type T>(T x) { u8! n = 1; n = 2; x.foo(); }")
    verify("void f<type T>(T x) { if false { missing(); } else { u8 n = 1; n = 2; } }", unreachable, immutable)
    verify("void f<type T>(T x) { bool flag = false; if flag { missing(); } else { missing2(); } }", unreachable, unknown)
    verify("void f<type T>(bool b) { if b { missing(); } }", unknown)
    verify("void f<type T>(T x) { u8 a = 1; if T == u8 { ~a; } a = 2; } void g() { f(1u8); }")
    verify("void f<type T>(T x) { u8 a = 1; if T == u8 { ~a; } a = 2; } void g() { f(1u16); }", immutable)
    verify("void f<type T>(T x) { u8 a = 1; if T == u8 { u8 b = a; } a = 2; }", immutable)
    verify("void f<type T>(T x) { if T == u8 { return; } else { return; } u8 a = 1; }", unreachable)
    verify("void f<type T>(T x) { x.foo(); } void g() { f(1u8); f(1u16); }", "type.unknown-member", "type.unknown-member")
    verify("type C<type T> { public void f(self) { missing(); } }", unknown)
    constrained = "type Buffer { bool op==<type U>(self, U other) if U == u8 { missing(); return true; } }"
    verify(constrained)
    verify(constrained + " bool test(Buffer x) => x == 1u8;", unknown, sites=(constrained.index("missing"),))
    rejected = constrained + " bool test(Buffer x) => x == 1u16;"
    verify(rejected, "type.declaration-condition", sites=(rejected.index("x == 1u16"),))
    verify("enum Maybe<type T> { Some(T), None } Maybe<T> empty<type T>() => None;")
    guarded = "void f<type T>(T x) { if T == u8 { missing(); u8 n = 0; n = 1; } }"
    verify(guarded)
    verify(guarded + " void g() { f(1u16); }")
    verify(guarded + " void g() { f(1u8); }", unknown, immutable)
    write = "void set<type T>(T* p) { *p = 1; }"
    verify(write)
    verify(write + " void f(u8!* p) { set(p); }")
    verify(write + " void f(u8* p) { set(p); }", immutable)
    returns = "u8 f<type T>(T x) { if T == u8 { return 1; } }"
    verify(returns)
    verify(returns + " void g() { f(1u8); }")
    verify(returns + " void g() { f(1u16); }", "type.return-path")
    verify("u8 f<type T>(T x) {}", "type.return-path")
    verify("u8 f<type T>(T x) { u8 a = 1; }", "type.return-path")


def grouped_arguments(exe: Path) -> None:
    source = ("void use(u8 n) {} i32 main() { "
              "use((1)); use(((2))); use((1 + 2)); use((4u8)); use(n := ((5))); return 0; }")
    rows = probe(exe, source)
    check(all(row["complete"] for row in rows), "grouped arguments left an incomplete MIR body")
    main = next(row for row in rows if row["function"] == "main")
    calls = [block["exit"] for block in main["blocks"] if block["exit"]["kind"] == "call"]
    check([[arg["place"]["type"] for arg in call["inputs"]] for call in calls] == [["u8"]] * 5,
          "grouped call arguments lost their resolved u8 type")
    bits = [item["op"] for block in main["blocks"] for item in block["instructions"]
            if item["op"].startswith("bits.") and item["place"]["type"] == "u8"]
    check(bits == [f"bits.{value}" for value in range(1, 6)], f"unexpected grouped values {bits}")
    ir = run(exe, "--emit", "ir", "--literal-code", source)
    main_emitted = any(line.startswith(b"define ") and b"@main(" in line for line in ir.stdout.splitlines())
    check(ir.returncode == 0 and not ir.stderr and main_emitted,
          f"grouped arguments failed to generate main IR: {ir.stderr.decode()}")
    probe(exe, "void use(u8 n) {} void f() { use((256)); }", ("type.literal-range",))

    helpers = ("type Item { public u8 n; } type Pair { public Item first, second; } "
               "void see(Item n) {} void edit(Item! n) {} void take(~Item n) {} "
               "void takeFirst(Pair pair) ~pair.first {} ")
    for arguments in (("n", "n!", "~n", "~pair"), ("(n)", "((n!))", "(~n)", "((~pair))")):
        view, mut, move, partial = arguments
        body = (f"void f(~Item! n, ~Pair pair) {{ see({view}); edit({mut}); take({move}); "
                f"takeFirst({partial}); auto remaining = pair.second.n; }}")
        f = next(row for row in probe(exe, helpers + body) if row["function"] == "f")
        calls = [block["exit"] for block in f["blocks"] if block["exit"]["kind"] == "call"]
        check(f["complete"] and [arg["access"] for call in calls for arg in call["inputs"]] ==
              ["read", "read", "move", "address"], "grouping changed the argument access")
    for group in ("{}", "({})"):
        for call, argument, code in (("edit", "n", "own.view-marker"),
                                     ("see", "n!", "own.view-marker"),
                                     ("take", "n", "own.missing-void-marker")):
            probe(exe, helpers + f"void f(~Item! n) {{ {call}({group.format(argument)}); }}", (code,))

    rows = probe(exe, "enum E { A, B(u8) } E empty() => (E:A); E payload() => (E:B)(1); "
                      "u8 id(u8 n) => n; u8 f() => (id)(1);")
    check(all(row["complete"] for row in rows), "grouping changed a callable or enum constructor")


def partial_void_contracts(exe: Path) -> None:
    types = ("type Item { public u16 n; } type Cell<type T> { public T value; public u16 id; } "
             "type Outer { public Cell<Item> cell; public u16 id; } ")
    readonly = "T read<type T>(Cell<T> c) ~c.value => c.value; "
    writable = "T take<type T>(Cell<T>! c) ~c.value { c.id = 1; return c.value; } "
    fixed = "void drop(Cell<u16> c) ~c.value {} "
    nested = "void dropNested(Outer o) ~o.cell.value.n {} "
    accepted = types + readonly + writable + fixed + nested + (
        "u16 fixed(~Cell<u16> c) { drop(~c); return c.id; } "
        "u16 generic(~Cell<u16> c) { read(~c); return c.id; } "
        "u16 update(~Outer! x) { take(c := (~(x.cell!))); return x.cell.id + x.id; } "
        "u16 nested(~Outer o) { dropNested(~o); return o.cell.id + o.id; } "
        "Cell<Item> make() => {value = {n = 2}, id = 42}; "
        "Item temporary() => take(make()); "
        "void takeAll(~Cell<Item>! c) { c.id = 1; } "
        "void forward(~Cell<Item> c) { takeAll(~c); }"
    )
    result = run(exe, "--emit", "mir", "--literal-code", accepted)
    check(not result.returncode and not result.stderr, result.stderr.decode())
    by_name = {row["function"]: row for row in functions(result.stdout)}
    for name, path, kind in (("fixed", ["value"], "u16"), ("generic", ["value"], "u16"),
                             ("update", ["cell", "value"], "Item"), ("nested", ["cell", "value", "n"], "u16")):
        function = by_name[name]
        consumed = [op["place"] for block in function["blocks"] for op in block["instructions"]
                    if op["op"] == "consume-part"]
        check(function["complete"] and len(consumed) == 1 and consumed[0]["type"] == kind
              and [step.get("name") for step in consumed[0]["path"]] == path, repr(consumed))

    receivers = probe(exe, types + ("type Views { public Item value; "
                      "public void read(self) ~self.value {} public void write(self!) ~self.value {} }"))
    for receiver in (row for row in receivers if row["function"] in {"read", "write"}):
        destroyed = [op["place"]["path"] for block in receiver["blocks"] for op in block["instructions"]
                     if op["kind"] == "destroy"]
        check([[part.get("name") for part in path] for path in destroyed] == [["value"]], repr(destroyed))

    for binding, argument, codes in (
        ("", "~c", ("own.view-marker",)),
        ("", "~c!", ("own.immutable",)),
        ("!", "~c", ("own.view-marker",)),
        ("!", "c!", ("own.missing-void-marker",)),
        ("!", "c", ("own.view-marker", "own.missing-void-marker")),
        ("!", "c := (~c)", ("own.view-marker",)),
    ):
        probe(exe, types + writable + f"void f(~Cell<Item>{binding} c) {{ take({argument}); }}", codes)
    for body, code in (
        ("void f(~Cell<Item>! c) { read(~c!); }", "own.view-marker"),
        ("void f(Cell<Item> c) { read(~c); }", "own.not-owned"),
        ("void f(Cell<Item>!* p) { take(~(*p)!); }", "type.void-place"),
        ("void f(Cell<Item> c) ~c.value, ~c.value.n {}", "own.contract-overlap"),
        ("void f(~Cell<Item> c) ~c.value {}", "own.contract-owned"),
        ("void f(~Cell<Item>! c) ~c.value {}", "own.contract-owned"),
        ("type Owned { public Item value; public void f(~self) ~self.value {} }", "own.contract-owned"),
        ("void f(~Cell<Item> c) ~c.missing {}", "own.contract-owned"),
        ("void f<type T>(~Cell<T> c) ~c.value {}", "own.contract-owned"),
        ("void f(~Cell<Item> c) ~c.value {} void use() { auto callable = f; }", "own.contract-owned"),
        ("void use() { auto callable = drop; }", "own.contract-callable"),
        ("type Private { u16 id; } void f(Private p) ~p.id {}", "own.contract-visibility"),
        ("type Guard { public u16 id; ~self {} } void f(Guard g) ~g.id {}", "own.destructor-field"),
        ("u16 f(~Cell<u16> c) { drop(~c); return c.value; }", "own.use-void"),
        ("Cell<u16> f(~Cell<u16> c) { read(~c); return c; }", "own.use-partial"),
        ("u16 f(~Outer o) { dropNested(~o); return o.cell.value.n; }", "own.use-void"),
        ("T f<type T>(Cell<T> c) ~c.value { c.id = 1; return c.value; } "
         "void use(~Cell<Item> c) { f(~c); }", "own.immutable"),
    ):
        probe(exe, types + readonly + writable + fixed + nested + body, (code,))

    probe(exe, types + ("void f(~Cell<Item> owned, Cell<Item> view) ~owned.value, ~view.value {} "
                       "void use() { auto callable = f; }"), ("own.contract-owned", "own.contract-callable"))

    invalid = ("void owned<type T>(~Cell<T> c) ~c.value, ~c.value {} "
               "void caller(~Cell<Item> item, ~Cell<u16> number) { owned(~item); owned(~number); }")
    rows = probe(exe, types + invalid, ("own.contract-owned", "own.contract-owned"))
    callees = [row for row in rows if row["function"] == "owned"]
    check(len(callees) == 2, repr([row["function"] for row in rows]))
    for callee in callees:
        parameter = next(i for i, local in enumerate(callee["locals"]) if local["name"] == "c")
        destroyed = [op["place"]["path"] for block in callee["blocks"] for op in block["instructions"]
                     if op["kind"] == "destroy" and op["place"]["local"] == parameter]
        check(destroyed == [[]], repr(destroyed))
    caller, = (row for row in rows if row["function"] == "caller")
    check(all(op["op"] != "consume-part" for block in caller["blocks"] for op in block["instructions"]),
          "an invalid partial contract reached call lowering")
    calls = [block["exit"] for block in caller["blocks"] if block["exit"]["kind"] == "call"]
    check([[arg["access"] for arg in call["inputs"]] for call in calls] == [["move"], ["move"]], repr(calls))

    for modifier, marker in (("!", "~c!"), ("", "~c")):
        other = "u16" if modifier else "u16!"
        grant = "" if modifier else "!"
        overlap = types + f"void cut(Cell<Item>{modifier} c, {other} id) ~c.value {{}} "
        for arguments in (f"{marker}, c.id{grant}", f"id := c.id{grant}, c := {marker}"):
            probe(exe, overlap + f"void f(~Cell<Item>! c) {{ cut({arguments}); }}", ("own.access-overlap",))
    probe(exe, types + "void cut(Cell<Item>! c, u16 id) ~c.value {} "
          "void f(~Cell<Item>! c) { cut(~c!, dup c.id); }")

    copyable = "type Copy { public u16 value, id; dup = auto; } "
    probe(exe, copyable + "void cut(Copy c) ~c.value {} u16 f(Copy c) { cut(c); return c.value; }")
    probe(exe, copyable + "void cut(Copy! c) ~c.value {} void f(~Copy! c) { cut(c!); }",
          ("own.missing-void-marker",))
    ir = run(exe, "--emit", "ir", "-O2", "--literal-code", types + writable +
             "i32 main() { Cell<Item>! c {value = {n = 2}, id = 42}; take(~c!); return c.id as i32; }")
    check(not ir.returncode and not ir.stderr and b"ret i32 1\n" in ir.stdout.replace(b"\r\n", b"\n"),
          f"mutable partial contract did not update the caller's field: {ir.stderr!r}\n{ir.stdout!r}")


def initialization_pages(exe: Path) -> None:
    start = ("type Pair { public i32 left, right; }\n"
             "i32 sample(bool flag, i32 x) {\nPair! first {left = x, right = x};\n")
    padding = "".join(f"i32 padding{i} = x + {i};\n" for i in range(265))
    large = start + padding + "Pair! last {left = x, right = x};\n"
    equal = "if flag { ~first.left; ~last.right; } else { ~last.right; ~first.left; }\n"
    loop = "for (i32! i = 0; i < 3; i += 1) { ~first.left; first.left = x; ~last.right; last.right = x; }\n"
    result = run(exe, "--emit", "mir", "--literal-code", large + loop + equal + "return first.right + last.left;\n}")
    check(result.returncode == 0 and not result.stderr, repr(result.stderr))
    body, = (fn for fn in functions(result.stdout) if fn["function"] == "sample")
    ids = {local["name"]: i for i, local in enumerate(body["locals"]) if local["name"] in {"first", "last"}}
    check(body["complete"] and ids["first"] < 32 and ids["last"] >= 1024, repr(ids))
    checks = [b["exit"] for b in body["blocks"] if b["exit"]["kind"] == "check"]
    check(len(checks) >= 265, "checked arithmetic did not exercise the failure edges")
    for exit in checks:
        panic = body["blocks"][exit["edges"][1]]
        check(panic["exit"]["kind"] == "panic" and not panic["instructions"], repr(panic))
    remaining = [
        (body["locals"][op["place"]["local"]]["name"], op.get("parts"))
        for b in body["blocks"] for op in b["instructions"]
        if op["kind"] == "destroy" and op["op"] == "remaining" and op["place"]["local"] in ids.values()
    ]
    check(remaining == [("last", [{"path": [".right"], "live": False}]),
                        ("first", [{"path": [".left"], "live": False}])], repr(remaining))

    different = "if flag { ~first.left; ~last.right; } else { ~first.right; ~last.left; }\n"
    result = run(exe, "--emit", "mir", "--literal-code", large + different + "return 0;\n}")
    messages = [(m[7], message) for m, message in diagnostic_messages(result)]
    check(result.returncode == 1 and messages == [
        ("own.merge-state", "`first` has different initialization states on incoming paths."),
        ("own.merge-state", "`last` has different initialization states on incoming paths."),
    ], repr(messages))

    tail = "if flag { ~first.left; return 0; } else { ~first.left; return 0; }\n"
    result = run(exe, "--emit", "mir", "--literal-code", start + tail + padding + "return first.left;\n}")
    messages = [(m[6], m[7], message) for m, message in diagnostic_messages(result)]
    check(result.returncode == 1 and messages == [
        ("warning", "flow.unreachable", "Unreachable code."),
        ("error", "own.use-void", "`first` has been voided at this place."),
    ], repr(messages))


def comptime_mutability(exe: Path) -> None:
    cases = (
        ("void read<type T>(T item) {} void call(u8! byte) { read<Actual>(byte!); }",
         "byte!", "own.view-marker"),
        ("void edit<type T>(T! item) {} void call(u8! byte) { edit<Actual>(byte); }",
         "byte);", "own.view-marker"),
        ("void edit<type T>(T item) { item = 9; } void call(u8! byte) { edit<Actual>(byte); }",
         "item = 9", "own.immutable"),
        ("void edit<type T>(~T item) { item = 9; } void call() { edit<Actual>(3u8); }",
         "item = 9", "own.immutable"),
        ("void edit<type T>(T[] items) { T saved = items[0]; saved = 9; } "
         "void call(Actual[] items) { edit(items); }", "saved = 9", "own.immutable"),
        ("void edit<type T>(T[] items) { auto saved = items[0]; saved = 9; } "
         "void call(Actual[] items) { edit(items); }", "saved = 9", "own.immutable"),
        ("void edit<type T>(T[] items) { for T item in items { item = 9; } } "
         "void call(Actual[] items) { edit(items); }", "item = 9", "own.immutable"),
        ("void edit<type T>() { for T item in 0u8..2u8 { item = 9; } } "
         "void call() { edit<Actual>(); }", "item = 9", "own.immutable"),
        ("enum Maybe<type T> { Some(T), else: None } "
         "void edit<type T>(~Maybe<T> source) { if (T item = source) { item = 9; } } "
         "void call() { edit<Actual>(Maybe<Actual>:Some(3u8)); }", "item = 9", "own.immutable"),
        ("type Holder<type T> { public void edit(self, T item) { item = 9; } } "
         "void call(Holder<Actual> holder, u8! byte) { holder.edit(byte); }", "item = 9", "own.immutable"),
        ("void edit<type T>(T item) { auto cb = [T saved = item]void() { saved = 9; }; cb(); } "
         "void call(u8 byte) { edit<Actual>(byte); }", "saved = 9", "own.immutable"),
    )
    for actual in ("u8", "u8!"):
        for template, marker, code in cases:
            source = template.replace("Actual", actual)
            result = run(exe, "--emit", "mir", "--no-std", "--literal-code", source)
            location = source.index(marker) + 1
            errors = [(line, column, kind) for _, line, column, _, _, kind in diagnostics(result)]
            check(result.returncode == 1 and errors == [(1, location, code)], f"{source}\n{result.stderr.decode()}")

    probe(exe, "void edit<type T>(T* pointer) { *pointer = 9; } "
          "void call(u8* pointer) { edit(pointer); }", ("own.immutable",))
    probe(exe, "void edit<type T>(T[] items) { items[0] = 9; } "
          "void call(u8[] items) { edit(items); }", ("own.immutable",))


def comparisons(exe: Path) -> None:
    pair = """type Price { bool op==<type T>(self, T other) => true; }
trait AbovePrice { bool op><type T>(self, T other); }
type Budget { trait AbovePrice { bool op><type T>(self, T other) => false; } }
bool affordable(Price a, Budget b) => a <= b;
bool covers(Budget b, Price a) => b >= a;"""
    mir = probe(exe, pair)
    typed = run(exe, "--emit", "types", "--literal-code", pair)
    check(typed.returncode == 0, typed.stderr.decode())
    reported = cast(Types, records("types", typed.stdout)[0])
    definitions = {row["instance"]: row for row in mir if "instance" in row}
    check(len(definitions) == 2 and {row["function"] for row in definitions.values()} == {"op>", "op=="}, repr(definitions))
    for name, text, reverse in (("affordable", "a <= b", True), ("covers", "b >= a", False)):
        function = next(row for row in mir if row["function"] == name)
        calls = [(i, b["exit"]) for i, b in enumerate(function["blocks"]) if b["exit"]["op"] == "operator"]
        check(len(calls) == 2, repr(calls))
        (_, ordering), (equal_block, equality) = calls
        branch = function["blocks"][ordering["edges"][0]]["exit"]
        check(branch["kind"] == "branch" and branch["edges"][1] == equal_block != branch["edges"][0], repr(branch))
        for call, op, owners, arguments in (
            (ordering, "op>", ("Budget", "Price"), ("b", "a")),
            (equality, "op==", ("Price", "Budget"), ("a", "b")),
        ):
            check(call.get("signature") == f"[]bool({', '.join(owners)})", repr(call))
            check(tuple(item["place"]["type"] for item in call["inputs"]) == owners, repr(call))
            check(tuple(function["locals"][item["place"]["local"]]["name"] for item in call["inputs"]) == arguments, repr(call))
            check(all(item["access"] == "read" for item in call["inputs"]), repr(call))
            instance = call.get("instance")
            assert instance is not None, repr(call)
            definition = definitions[instance]
            check(definition["function"] == op and call.get("target", {}).get("decl") == definition["decl"], repr(call))
        compare = next(expr for expr in reported["expressions"] if expr["begin"] == pair.index(text) and "equalityTarget" in expr)
        check(compare.get("target", {}).get("index") == ordering.get("target", {}).get("decl")
              and compare.get("instance") == ordering.get("instance"), repr(compare))
        check(compare.get("equalityTarget", {}).get("index") == equality.get("target", {}).get("decl")
              and compare.get("equalityInstance") == equality.get("instance"), repr(compare))
        check(compare.get("comparisonReversed", False) == reverse and compare.get("equalityReversed", False) != reverse, repr(compare))

    default = ("trait Eq { bool op==<type T>(self, T other) => true; } "
               "type A { trait Eq {} } type B { trait Eq {} } ")
    same = probe(exe, default + "bool same(A a, A b) => a == b;")
    check(sum(row.get("instance") is not None for row in same) == 1, repr(same))
    probe(exe, default + "bool different(A a, B b) => a == b;", ("type.ambiguous-operator",))
    overrides = """trait Eq { bool op==<type T>(self, T other); }
type A { trait Eq { bool op==<type T>(self, T other) => true; } }
type B { trait Eq { bool op==<type T>(self, T other) => false; } }
bool different(A a, B b) => a == b;"""
    ambiguous = run(exe, "--emit", "mir", "--literal-code", overrides)
    check(tuple(row[-1] for row in diagnostics(ambiguous)) == ("type.ambiguous-operator",), ambiguous.stderr.decode())
    notes = [line for line in ambiguous.stderr.splitlines() if line.startswith(b"note: Candidate")]
    check(len(notes) == 2 and b"<literal-code>:2:" in notes[0] and b"<literal-code>:3:" in notes[1], repr(notes))
    probe(exe, "trait First { bool op==(self, B other) => true; } "
          "trait Second { bool op==(self, B other) => true; } type A { trait First {} trait Second {} } "
          "type B { bool op==(self, A other) => true; } bool cmp(A a, B b) => a == b;",
          ("type.ambiguous-operator",))
    probe(exe, "trait Eq { bool compare(self); bool op==(self, type(self) other) if true => self.compare(); } "
          "type A { bool compare(self, u8 n) => false; trait Eq { bool compare(self) => true; } } "
          "bool equal(A a, A b) => a == b;")
    fallback = "type B { bool op==(self, A other) => true; } bool cmp(A a, B b) => a == b;"
    for candidate in (
        "trait Small = u8 | u16; type A { bool op==<Small T>(self, T other) => false; } ",
        "type A { bool op==<type Undeduced>(self, B other) => false; } ",
        "bool allowed<type T> = T == u8; type A { bool op==<type T>(self, T other) if allowed<T> { return false; } } ",
    ):
        probe(exe, candidate + fallback)
        rejected = run(exe, "--emit", "types", "--literal-code", candidate + fallback)
        result = cast(Types, records("types", rejected.stdout)[0])
        check(not result["instances"], f"a rejected candidate made instances: {result['instances']}")
    probe(exe, "bool runtime() => true; type A { bool op==<type T>(self, T other) if runtime() => true; } " + fallback,
          ("type.declaration-condition",))
    probe(exe, "type A { bool op==<type T>(self, T other) => other.missing; } "
          "trait Small = u8 | u16; type B { bool op==<Small T>(self, T other) => true; } bool cmp(A a, B b) => a == b;",
          ("type.unknown-member",))
    probe(exe, "type A { bool op>(self, i32 n) => true; bool op==(self, i16 n) => false; } bool cmp(A a) => 3 <= a;",
          ("type.comparison",))
    probe(exe, "type A { bool op<(self, u8 n) => true; } bool cmp(A a, u8 n) => n < a;", ("type.comparison",))
    probe(exe, "type A { bool op<(self, i32 n) => true; } "
          "bool cmp(A a) { []bool(A, i32) f = A:op<; return f(a, 3); }")
    probe(exe, 'type A { bool op==(self, u16[1] chars) => true; } bool cmp(A a) => "x" == a;')
    probe(exe, "enum E as u8 { A, } type B { bool op==(self, E e) => true; } bool cmp(B b) => A == b;")
    probe(exe, "enum Invalid as u8 { A, bool op<(u8 n, self) => false; } "
          "trait InvalidRequirement { bool op>(u8 n, self); } "
          "trait Valid { bool op==(self, u8 n); } type InvalidImplementation { trait Valid { bool op==(u8 n, self) => false; } }",
          ("parse.comparison-receiver", "parse.comparison-receiver", "parse.comparison-receiver", "type.trait-required"))

    with TemporaryDirectory(dir=exe.parent) as folder:
        library = Path(folder) / "library.aoo"
        library.write_text("module comparison_lib; export type Price {} "
                           "export trait Above { bool op>(self, Price other) => true; } export type Budget { trait Above {} }",
                           encoding="utf-8")
        use = "bool covered(lib:Price price, lib:Budget budget) => price < budget;"
        import_lib = "import module comparison_lib as lib; "
        for alias, expected in (("trait Alias = lib:Above; ", ()), ("", ("type.comparison",))):
            result = run(exe, "--emit", "mir", library, "--literal-code", import_lib + alias + use)
            check(tuple(row[-1] for row in diagnostics(result)) == expected, result.stderr.decode())

    source = "import std:text:String; bool wrong(String s, u16[1] other) => s == other;"
    result = run(exe, "--emit", "mir", "--literal-code", source, shipped_std=True)
    check(tuple(row[-1] for row in diagnostics(result)) == ("type.declaration-condition",), result.stderr.decode())


def focused(exe: Path) -> None:
    unreachable(exe)
    generic_bodies(exe)
    grouped_arguments(exe)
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
    probe(exe, prefix + "void f(~Box[4] a) { Box[4] v = [Box {n = 1}, ... = a, Box {n = 2}]; auto left = a[0]; auto right = a[3]; auto middle = a[2]; }", ("own.use-void",))
    probe(exe, prefix + "void f(Box!* p) { ~*p; *p := Box {n = 1}; }")

    view = "type Pair { public Box first, second; } "
    probe(exe, prefix + view + "void f(Pair p) { auto {first} = p; }", ("own.not-owned",))
    probe(exe, prefix + view + "void f(~Pair p) { auto {first} = p; auto x = p.first; }", ("own.use-void",))
    probe(exe, prefix + "type Guard { public Box x; ~self {} } void f(~Guard g) { auto {x} = g; }", ("own.destructor-field",))
    probe(exe, prefix + "Box item {n = 2}; type Holder {public Box item;} Holder f() => Holder {item};", ("own.not-owned",))
    probe(exe, "void f(~u32*~>^ numbers) { auto rest = in numbers; numbers(); }", ("own.use-void",),
          ROOT / "tools/fixtures/std/iterator.aoo")
    probe(exe, "u32~>void g() { yield 1; } void f() { auto it = g(); auto k = in it; for void in it {} }", ("own.use-void",))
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
    destroyed = [op for b in f["blocks"] for op in b["instructions"] if op["kind"] == "destroy" and op["place"]["type"] == "Box"]
    check(len(destroyed) == 1 and not destroyed[0].get("ifLive"), "the right operand must destroy its own temporary before joining the short-circuit paths")
    f = probe(exe, "enum E { A, B(u8) } u8 get(E e) => match e { A => 0; B(n) => n; };")[0]
    check(any(b["exit"]["kind"] == "switch" for b in f["blocks"]), "missing enum dispatch")
    f = probe(exe, "usize count(u8[] xs) { usize! n = 0; for auto x in xs { n += 1; if n == 3 { break; } } return n; }")[0]
    check(any(b["exit"]["op"] == "iterator-next" for b in f["blocks"]), "loop failed to advance its iterator")
    f = probe(exe, "[]u8(u8) identity = [] u8 (u8 x) => x;")[0]
    check(f["complete"] and "lambda" in f, "missing global lambda body")
    probe(exe, "void hole() {...}", ("parse.hole",))


def definition_ownership_paths(exe: Path) -> None:
    common = ("type Text { public u8 n; ~self {} } Text make() => {n = 1}; "
              "void eat(~Text value) {} bool take(~Text value) => true; void whole(~Text[2] xs) {} ")
    flag_calls = ("f<false>(make());", "f<true>(make());")
    for definition, calls in (
        ("void f<bool B>(~Text t) { bool c = B && take(~t); }", flag_calls),
        ("void f<bool B>(~Text t) { bool c = B || take(~t); }", flag_calls),
        ("void f<bool B>(~Text t) { bool flag = B; bool c = flag && take(~t); }", flag_calls),
        ("void f<type T>(~Text t) { if T == u8 && take(~t) {} }", ("f<u8>(make());", "f<u16>(make());")),
        ("void f<bool B>(~Text t) { for B { eat(~t); break; } }", flag_calls),
        ("void f<bool B>(~Text t) { for (; B;) { eat(~t); break; } }", flag_calls),
        ("void f<bool... B>(~Text t) { bool c = ...&&(B) && take(~t); }",
         ("f<true, true>(make());", "f<false, true>(make());")),
        ("void f<bool... B>(~Text t) { bool c = ...||(B) || take(~t); }",
         ("f<true, false>(make());", "f<false, false>(make());")),
    ):
        for instances in ((), calls[:1], calls[1:], calls):
            probe(exe, common + definition + " void use() { " + " ".join(instances) + " }")
    for body in ("eat(~xs[N]);", "eat(~xs[1 - N]);", "usize index = N; eat(~xs[index]);",
                 "eat(~xs[N]); xs[N] = make(); whole(~xs);"):
        definition = f"void f<usize N>(~Text[2] xs) {{ {body} }}"
        calls = ("f<0>([make(), make()]);", "f<1>([make(), make()]);")
        for instances in ((), calls[:1], calls[1:], calls):
            probe(exe, common + definition + " void use() { " + " ".join(instances) + " }")

    probe(exe, common + "void f<type T>(~Text t, bool q) { bool c = q && take(~t); }", ("own.merge-state",))
    probe(exe, common + "void f<type T>(~Text[2] xs, usize i) { eat(~xs[i]); }", ("own.dynamic-element-move",))
    dependent = common + "void f<bool B>(~Text t) { bool c = B && take(~t); eat(~t); }"
    probe(exe, dependent)
    probe(exe, dependent + "void use() { f<false>(make()); }")
    probe(exe, dependent + "void use() { f<false>(make()); f<true>(make()); }", ("own.use-void",))


def generic_loop_posts(exe: Path) -> None:
    common = "type Text { public u8 n; ~self {} } Text make() => {n = 1}; "
    for head, tail, instances in (
        ("void f(~Text c, bool ready, bool skip)", "", ""),
        ("void f<type T>(~Text c, bool ready, bool skip)", "", "void use() { f<u8>(make(), false, false); f<u16>(make(), true, true); }"),
        ("type Runner<type T> { public void f(self, ~Text c, bool ready, bool skip)", " }",
         "void use(Runner<u8> a, Runner<u16> b) { a.f(make(), false, false); b.f(make(), true, true); }"),
    ):
        for body in ("~c;", "~c; continue;", "if skip { ~c; continue; } ~c;", "if skip { break; } ~c;"):
            definition = f"{head} {{ for (; ready; c = make()) {{ {body} }} }}{tail}"
            probe(exe, common + definition)
            if instances:
                probe(exe, common + definition + instances)
        bad = common + f"{head} {{ for (; ready; c = make()) {{ if skip {{ continue; }} }} }}{tail}"
        probe(exe, bad, ("own.immutable",))
        if instances:
            probe(exe, bad + instances, ("own.immutable",))


def never_arguments(exe: Path, root: Path) -> None:
    header = root / "call.h"
    root.mkdir(parents=True, exist_ok=True)
    header.write_text("void c_use(unsigned char a, unsigned char b, unsigned char c);", encoding="utf-8")
    common = ("void use(u8 a, u8 b, u8 c) {} ^ stop() { for {} } "
              "type Handler { public void use(self, u8 a, u8 b, u8 c) {} } "
              "enum E { Make(u8) } import \"C\":c_use; ")
    for call, count in (("use", 3), ("h.use", 3), ("fn", 3), ("c_use", 3), ("E:Make", 1)):
        for slot in range(count):
            for argument in ("if (flag) { return; } else { return; }", "match k { 0 { return; } else { return; } }", "stop()"):
                arguments = ["1"] * count
                arguments[slot] = argument
                text = common + f"void f(bool flag, u8 k, Handler h, []void(u8,u8,u8) fn) {{ {call}({', '.join(arguments)}); }}"
                mir = run(exe, "--emit", "mir", header, "--literal-code", text)
                ir = run(exe, "--emit", "ir", header, "--literal-code", text)
                check(not diagnostics(mir) and not diagnostics(ir), mir.stderr.decode() + ir.stderr.decode())
                fn, = (row for row in functions(mir.stdout) if row["function"] == "f")
                calls = [block["exit"] for block in fn["blocks"] if block["exit"]["kind"] == "call"]
                check(len(calls) == (1 if argument == "stop()" else 0), repr(calls))
    probe(exe, "void use(u8 n) {} void f<bool B>() { use(if (B) { return; } else 1); } void g() { f<true>(); f<false>(); }")
    for action in ("break", "continue"):
        probe(exe, f"void use(u8 a, u8 b) {{}} void f(bool flag) {{ for flag {{ use(1, if (flag) {{ {action}; }} else {{ {action}; }}); }} }}")


def exact_error(result: CompletedProcess[bytes], source: str, marker: str, code: str) -> None:
    wanted = source.index(marker) + 1
    actual = [(line, column, category) for _, line, column, _, _, category in diagnostics(result)]
    check(actual == [(1, wanted, code)], f"{source}\n{actual!r}\n{result.stderr.decode()}")


def forward_global_values(exe: Path, root: Path) -> None:
    root.mkdir(parents=True, exist_ok=True)
    imported = root / "values.aoo"
    constants = "u32 Limit = 5; usize One = 1; usize Big = 9; u32 Zero = 0; u8 Max = 255;"
    chain = ("u32 Limit = Base + 1; u32 Base = 4; usize One = Two - 1; usize Two = 2; "
             "usize Big = Eight + 1; usize Eight = 8; u32 Zero = Limit - 5; u8 Max = Near + 1; u8 Near = 254;")
    common = "type Text { public u8 n; ~self {} } void eat(~Text t) {} void swap(u8! a, u8! b) {} "
    public = "import values:{Limit, One, Big, Zero, Max}; "
    imported.write_text("module values; export " + chain.replace("; ", "; export "), encoding="utf-8")
    cases = (
        ("void f(u32 c) { match c { Limit {} else {} }; }", "", ""),
        ("enum Q { A = Limit, B }", "", ""),
        ("u8[1] f() => [7; One];", "", ""),
        ("void f(~Text[3] a) { eat(~a[One]); }", "", ""),
        ("u8 f(u8[3] a) => a[Big];", "a[Big]", "type.index-bounds"),
        ("u8[] f(u8[3] a) => a[Big..];", "a[Big..]", "type.slice-range"),
        ("u32 f() => 1u32 / Zero;", "1u32 / Zero", "type.integer-operation"),
        ("u8 f() => Max + 1;", "Max + 1", "type.integer-operation"),
        ("void f(u8[3]! a) { swap(a[One]!, a[1]!); }", "a[1]!", "own.access-overlap"),
    )
    use = root / "use.aoo"
    for body, marker, code in cases:
        for source in (constants + " " + common + body, common + body + " " + constants, common + body + " " + chain):
            output = run(exe, "--emit", "mir", "--literal-code", source)
            if code:
                exact_error(output, source, marker, code)
            else:
                check(not diagnostics(output), output.stderr.decode())
        source = public + common + body
        use.write_text(source, encoding="utf-8")
        for inputs in ((imported, use), (use, imported)):
            output = run(exe, "--emit", "mir", *inputs)
            if code:
                exact_error(output, source, marker, code)
            else:
                check(not diagnostics(output), output.stderr.decode())
    probe(exe, "u8 f() => Number + 1; u8! Number = 255;")
    probe(exe, "u8 A = B; u8 B = A;", ("type.global-initializer", "type.global-initializer"))
    for source, marker in (
        ("bool f() => false && Broken == 0; u8 Broken = 255u8 + 1;", "255u8 + 1"),
        ("u8 f() => #arith:wrapping(Broken + 1); u8 Broken = 255u8 + 1;", "255u8 + 1"),
    ):
        exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, marker, "type.integer-operation")


def partial_address_and_indirect_overlap(exe: Path) -> None:
    common = "type Text { public u8 n; ~self {} } type Pair { public Text a; public u8 b; } "
    probe(exe, common + "void f(Pair p) ~p.a { auto q = &p.a; auto n = &p.a.n; }")
    for declaration, marker, code in (
        ("void f(Pair p) ~p.a { auto q = &p.b; }", "&p.b", "own.parameter-address"),
        ("void f(Pair p) ~p.a { auto q = &p; }", "&p;", "own.parameter-address"),
        ("Text* f(Pair p) ~p.a { return &p.a; }", "return &p.a", "own.pointer-escape"),
        ("void f(Pair p) ~p.a { auto q = &p.a; ~p.a; }", "~p.a;", "own.address-exposed"),
    ):
        source = common + declaration
        exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, marker, code)

    common = "type Holder { public u8[2] xs; public u8 z; } void swap(u8! a, u8! b) {} "
    params = "Holder!* p, Holder!* q, usize i, usize j, u8![][] s, u8!* byte"
    for first, second in (("p->z!", "p->z!"), ("p->xs[i]!", "p->xs[i]!"), ("s[i][0]!", "s[i][0]!")):
        source = common + f"void f({params}) {{ swap({first}, {second}); }}"
        exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, second + ");", "own.access-overlap")
    for first, second in (("p->xs[0]!", "p->xs[1]!"), ("s[i][0]!", "s[i][1]!"), ("p->xs[i]!", "p->xs[j]!"),
                          ("s[i][j]!", "s[j][i]!"), ("p->z!", "q->z!"), ("byte[i]!", "byte[i]!")):
        probe(exe, common + f"void f({params}) {{ swap({first}, {second}); }}")
    known = ("void f(bool b) { Holder! a = {xs=[1,2], z=0}; Holder!* saved = &a!; Holder!*! other = &a!; "
             "if b { other = saved; } else { other = &a!; } swap(saved->z!, other->z!); }")
    source = common + known
    exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, "other->z!", "own.access-overlap")
    source = ("void both(u8!* a, u8!* b) {} void f(bool b) { u8! a = 1, c = 2; u8!*! p = &a!; "
              "if b { p = &c!; } both(p, p); }")
    exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, "p);", "own.access-overlap")


def ownership_diagnostic_counts(exe: Path) -> None:
    common = "type Text { public u8 n; ~self {} } void two(~Text a, ~Text b) {} "
    for body, marker, code in (
        ("void f(~Text t) { two(~t, ~t); }", "~t);", "own.use-void"),
        ("void f(u8[2]! a) { swap(a[1]!, a[1]!); }", "a[1]!);", "own.access-overlap"),
    ):
        source = common + "void swap(u8! a, u8! b) {} " + body
        exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, marker, code)
    common += "enum E { Ok(Text), else: Bad, ~self {} } "
    for body, marker in (("Text result = value else return;", "value else"),
                         ("if (auto result = value) {}", "value) {}"), ("for auto result = value {}", "value {}")):
        source = common + f"void f(~E value) {{ {body} }}"
        output = run(exe, "--emit", "mir", "--literal-code", source)
        exact_error(output, source, marker, "own.destructor-field")
        check("Cannot unwrap a value" in output.stderr.decode(), output.stderr.decode())
    probe(exe, "void swap(u8! a, u8! b) {} void f(u8[2]! a) { swap(a[0]!, a[0]!); swap(a[1]!, a[1]!); }",
          ("own.access-overlap", "own.access-overlap"))

    text = "type Text { public u8 n; ~self {} public void close(~self, Text other) {} } "
    for head, body, marker, code in (
        ("void both(~Text owned, Text seen) {}", "both(~t, t);", "t);", "own.use-void"),
        ("", "t.close(t);", "t);", "own.use-void"),
        ("void both(Text seen, ~Text owned) {}", "both(t, ~t);", "~t);", "own.access-overlap"),
    ):
        source = text + head + f" void f(~Text t) {{ {body} }}"
        exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, marker, code)
    partial = text + "type Pair { public Text a,b; } "
    for signature, call, marker, code in (
        ("Pair p, Text seen", "hand(~p, p.a);", "p.a);", "own.use-void"),
        ("Text seen, Pair p", "hand(p.a, ~p);", "~p);", "own.access-overlap"),
    ):
        source = partial + f"void hand({signature}) ~p.a {{}} void f(~Pair p) {{ {call} }}"
        exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, marker, code)
    probe(exe, partial + "void hand(Pair p, Text seen) ~p.a {} void f(~Pair p) { hand(~p, p.b); }")
    nested = (text + "void both(~Text a, u8 n) {} u8 from(Text k, u8 n) => n; "
              "void f(~Text t, bool flag) { both(~t, from(t, if (flag) { return; } else { return; })); }")
    exact_error(run(exe, "--emit", "mir", "--literal-code", nested), nested, "t, if", "own.use-void")


def definition_owned_operations(exe: Path) -> None:
    common = ("type Text { public u8 n; ~self {} public void close(~self, Text other) {} public void read(self) {} } "
              "void eat(~Text t) {} bool take(~Text t) => true; void use(u8 n) {} "
              "type Holder { u8 hidden; } enum Link { Open(Text), else: Closed, ~self {} }\n")
    cases = (
        ("~Text t", "{\n eat(t); }", "own.missing-void-marker"),
        ("u8! m", "{\n use(m!); }", "own.view-marker"),
        ("Text! t", "{\n (t!).read(); }", "own.receiver-marker"),
        ("u8! n", "{\n match n! { 0 {} else {} }; }", "own.match-grant"),
        ("Text t", "{\n auto a = dup t; }", "own.disabled-dup"),
        ("~Text t", "{\n Text a := t; }", "own.transfer-place"),
        ("u8[] v", "{\n for auto! x in v {} }", "own.loop-grant"),
        ("u8[] v", "{\n for auto x in ~v {} }", "own.loop-void"),
        ("Holder p", "\n ~p.hidden {}", "own.contract-visibility"),
        ("~Link link", "{\n Text t = link else return; }", "own.destructor-field"),
        ("~Link link", "{\n if (auto t = link) {} }", "own.destructor-field"),
        ("~Link link", "{\n for auto t = link {} }", "own.destructor-field"),
        ("", "{\n auto callback = [] void (~Text k) { eat(~k); eat(~k); }; }", "own.use-void"),
        ("", "{\n auto callback = [] void (~Text k) { eat(k); }; }", "own.missing-void-marker"),
        ("", "{\n auto callback = [] void (bool flag, ~Text k) { if flag { eat(~k); } }; }", "own.merge-state"),
        ("", "{\n auto callback = [] u8* (~u8 k) => &k; }", "own.pointer-escape"),
        ("~Text t", "{\n auto callback = [Text held = t] void () { eat(~held); }; }", "own.not-owned"),
        ("", "{\n auto callback = [] void () { auto nested = [] void (~Text k) { eat(~k); eat(~k); }; }; }", "own.use-void"),
    )
    for params, body, code in cases:
        arguments = {"~Text t": "~t", "Text! t": "t!", "Text t": "t", "~Link link": "~link", "Holder p": "~p",
                     "u8[] v": "v", "u8! m": "m!", "u8! n": "n!", "": ""}[params]
        caller_params = "~Holder p" if params == "Holder p" else params
        caller_tail = ", " + caller_params if caller_params else ""
        for method in (False, True):
            params_tail = ", " + params if params and method else params
            signature = f"type ReceiverGEN {{ public void f(self{params_tail})" if method else f"void fGEN({params})"
            template = common + signature + body + (" }" if method else "")
            plain = run(exe, "--emit", "mir", "--literal-code", template.replace("GEN", ""))
            expected = [(line, column, kind) for _, line, column, _, _, kind in diagnostics(plain)]
            check(len(expected) == 1 and expected[0][2] == code, template + "\n" + plain.stderr.decode())
            generic = template.replace("GEN", "<type T>")
            for picked in ((), ("u8",), ("u8", "u16"), ("u16", "u8")):
                source = generic
                for j, arg in enumerate(picked):
                    source += (f"\nvoid inst{j}(Receiver<{arg}> r{caller_tail}) {{ r.f({arguments}); }}" if method
                               else f"\nvoid inst{j}({caller_params}) {{ f<{arg}>({arguments}); }}")
                output = run(exe, "--emit", "mir", "--literal-code", source)
                actual = [(line, column, kind) for _, line, column, _, _, kind in diagnostics(output)]
                check(actual == expected and b"Instantiated here" not in output.stderr, source + "\n" + output.stderr.decode())

    for body in ("bool c = B && take(~t);", "if B { eat(~t); }"):
        source = common + f"void f<bool B>(~Text t, ~Text w) {{ {body} eat(~w); eat(~w); }}"
        for tail in ("", " void g(~Text t, ~Text w) { f<true>(~t,~w); }",
                     " void g(~Text t, ~Text w, ~Text x, ~Text y) { f<true>(~t,~w); f<false>(~x,~y); }"):
            probe(exe, source + tail, ("own.use-void",))
    for body in ("T* f<type T>(~T value) => &value;", "T* f<type T>(T!* p) { T a := *p; return &a; }"):
        probe(exe, common + body, ("own.pointer-escape",))
    probe(exe, common + "void f<type T>(~T t) { auto a = dup t; }")

    guarded_codes: set[str] = set()
    for params, body, code in cases:
        if not body.startswith("{") or code in guarded_codes:
            continue
        guarded_codes.add(code)
        guarded = "if T == u16 {" + body[1:]
        arguments = {"~Text t": "~t", "Text! t": "t!", "Text t": "t", "~Link link": "~link",
                     "u8[] v": "v", "u8! m": "m!", "u8! n": "n!", "": ""}[params]
        method_params = ", " + params if params else ""
        for definition, invocation in (
            (f"void f<type T>({params}) {{ {guarded} }}", f"void inst({params}) {{ f<X>({arguments}); }}"),
            (f"type R<type T> {{ public void f(self{method_params}) {{ {guarded} }} }}",
             f"void inst(R<X> r{method_params}) {{ r.f({arguments}); }}"),
            (f"void f<type T>() {{ auto nested = [] void ({params}) {{ {guarded} }}; }}", "void inst() { f<X>(); }"),
        ):
            source = common + definition
            probe(exe, source)
            probe(exe, source + invocation.replace("X", "u8"))
            plain = source.replace("<type T>", "").replace("T == u16", "true")
            reference = run(exe, "--emit", "mir", "--literal-code", plain)
            expected = [(line, column, kind) for _, line, column, _, _, kind in diagnostics(reference)]
            check(len(expected) == 1 and expected[0][2] == code, plain + "\n" + reference.stderr.decode())
            selected = source + invocation.replace("X", "u16")
            output = run(exe, "--emit", "mir", "--literal-code", selected)
            actual = [(line, column, kind) for _, line, column, _, _, kind in diagnostics(output)]
            check(actual == expected and b"Instantiated here" in output.stderr, selected + "\n" + output.stderr.decode())


def parametric_dup_ownership(exe: Path) -> None:
    common = ("type Text { public u8 n; ~self {} } type Box<type T> { public T v; dup = auto; } "
              "type Raw<type T> { public T v; } enum Opt<type T> { Some(T), else: None } "
              "void eat<type T>(~T value) {} void two<type T>(~T a, ~T b) {} void put<type T>(~T a, T! b) {} ")
    missing, overlap = "own.missing-void-marker", "own.access-overlap"
    cases = (
        ("void f<type T>(~T a) { eat(a); }", "~X x", "f<X>(~x);", ("a);",)),
        ("Opt<T> f<type T>(T a) => Some(a);", "X x", "f<X>(x);", ("a);",)),
        ("R f<type T, type R>(T[] a, []R(~T) g) => g(a[0]);", "X[] x, []u8(~X) g", "f<X,u8>(x,g);", ("a[0]",)),
        ("void f<type T>(~T[2] a) { eat(a); }", "~X[2] x", "f<X>(~x);", ("a);",)),
        ("void f<type T>(~Box<T> a) { eat(a); }", "~Box<X> x", "f<X>(~x);", ()),
        ("void f<type T>(~T a) { eat(a); eat(a); }", "~X x", "f<X>(~x);", ("a); eat", "a); }")),
        ("void f<type T>() { auto g = [] void (~T k) { eat(k); }; }", "", "f<X>();", ("k);",)),
        ("void f<type T>(~T a) { two(a, ~a); }", "~X x", "f<X>(~x);", ("a, ~a", "~a);")),
        ("void f<type T>(~T! a) { put(a, a!); }", "~X! x", "f<X>(~x!);", ("a, a!", "a!);")),
        ("type C<type T> { public void eatSelf(self, ~T a) {} public void f(self, ~T a) { self.eatSelf(a); } }",
         "C<X> c, ~X x", "c.f(~x);", ("a);",)),
    )
    for definition, params, call, markers in cases:
        source = common + definition
        probe(exe, source)
        def instantiate(name: str) -> str:
            return source + f" void inst({params.replace('X', name)}) {{ {call.replace('X', name)} }}"
        probe(exe, instantiate("u8"))
        if not markers:
            continue
        codes = (missing, overlap) if "two(a" in definition or "put(a" in definition else (missing,) * len(markers)
        output = run(exe, "--emit", "mir", "--literal-code", instantiate("Text"))
        expected = [(1, source.rindex(marker) + 1, code) for marker, code in zip(markers, codes, strict=True)]
        actual = [(line, column, code) for _, line, column, _, _, code in diagnostics(output)]
        check(actual == expected and b"Instantiated here" in output.stderr, instantiate("Text") + "\n" + output.stderr.decode())

    for declaration, marker, code in (
        ("void f<type T>(~Text t) { eat(t); }", "t);", missing),
        ("void f<type T>(~Raw<T> a) { eat(a); }", "a);", missing),
        ("void f<type T, usize N>(~Raw<T>[N] a) { eat(a); }", "a);", missing),
        ("void f<type T>(~T a) { eat(~a); eat(~a); }", "~a); }", "own.use-void"),
        ("void f<type T>(~T a) { two(~a, a); }", "a);", "own.use-void"),
        ("type C<type T> { public u8 n; dup = void if T == u16; } void f<type T>(~C<T> a) { eat(a); }", "a);", missing),
        ("void partial<type T>(Raw<T> p) ~p.v {} void f<type T>(~Raw<T> a) { partial(a); }", "a);", missing),
        ("void partial<type T>(Box<T>! p) ~p.v {} void f<type T>(~Box<T>! a) { partial(a!); }", "a!);", missing),
        ("type No<type T> { public T v; dup = void; } void partial<type T>(No<T> p) ~p.v {} "
         "void f<type T>(~No<T> a) { partial(a); }", "a);", missing),
    ):
        source = common + declaration
        output = run(exe, "--emit", "mir", "--literal-code", source)
        exact_error(output, source, marker, code)
        check(b"Instantiated here" not in output.stderr, output.stderr.decode())

    probe(exe, common + "void partial<type T>(Box<T> box) ~box.v {} "
          "void f<type T>(Box<T> box) { partial(box); partial(box); } void inst(Box<u8> box) { f(box); }")
    probe(exe, common + "type C<type T> { public u8 n; dup = auto if T == u8; } "
          "void f<type T>(C<T> a) { eat(a); eat(a); } void inst(C<u8> a) { f(a); }")
    probe(exe, common + "type C<type T> { public u8 n; dup = auto; } "
          "void f<type T>(C<T> a) { eat(a); eat(a); } void inst(C<Text> a) { f(a); }")
    probe(exe, common + "T f<type T>(T a) { auto g = [T saved = a] T () => saved; return g(); } "
          "u8 inst(u8 a) => f(a);")
    for field in ("A<T[]> x;", "A<T[2]> x;", "A<T[]>* x;"):
        for mode in ("", "dup = void;", "~self {}"):
            probe(exe, f"type A<type T> {{ public {field} {mode} }} void f<type T>(~A<T> a) {{}}")
    probe(exe, "enum Chain<type T> { More(Chain<T[2]>), End } void f<type T>(~Chain<T> a) {}")
    recursive = "type Node<type T> { public Node<T[2]>* link; } "
    probe(exe, recursive + "void f<type T>(~Node<T> a) {}")
    source = common + recursive + "void f<type T>(~Node<T> a) { eat(a); }"
    exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, "a);", missing)
    for condition, flips in (("B", False), ("!B", True), ("B && true", False), ("false || B", False),
                             ("true && B", False), ("B == true", False), ("B != false", False)):
        source = (common + f"type C<bool B> {{ public u8 n; dup = auto if {condition}; }} "
                  "void f<bool B>(~C<B> a) { eat(a); }")
        good, bad = ("false", "true") if flips else ("true", "false")
        good_call = f"void ok(~C<{good}> x) {{ f<{good}>(~x); }}"
        bad_call = f"void no(~C<{bad}> x) {{ f<{bad}>(~x); }}"
        probe(exe, source)
        probe(exe, source + good_call)
        for calls in (good_call + bad_call, bad_call + good_call):
            text = source + calls
            output = run(exe, "--emit", "mir", "--literal-code", text)
            exact_error(output, text, "a);", missing)
            about = f"Instantiated here at <literal-code>:1:{text.index(f'f<{bad}>(~x)') + 1}."
            check(about.encode() in output.stderr, text + "\n" + output.stderr.decode())
    for definition, good, bad in (
        ("void f<type T>(T p) ~p.hidden {}", "f<Visible>(~x);", "f<Private>(~x);"),
        ("type R<type T> { public void f(self,T p) ~p.hidden {} }", "r.f(~x);", "r.f(~x);"),
    ):
        source = "type Visible { public u8 hidden; } type Private { u8 hidden; } " + definition
        method = "type R" in definition
        probe(exe, source)
        for name, call in (("Visible", good), ("Private", bad)):
            receiver = f"R<{name}> r, " if method else ""
            text = source + f" void inst({receiver}~{name} x) {{ {call} }}"
            output = run(exe, "--emit", "mir", "--literal-code", text)
            if name == "Visible":
                check(not diagnostics(output), text + "\n" + output.stderr.decode())
            else:
                exact_error(output, text, "~p.hidden", "own.contract-visibility")


def nested_argument_moves(exe: Path) -> None:
    common = ("type Text { public u8 n; ~self {} } bool take(~Text a) => true; "
              "void hold(~Text a, bool c) {} void both(~Text a, Text b) {} void see(Text a, bool c) {} ")
    for body, marker, code in (
        ("hold(~t, take(~t));", "~t));", "own.use-void"),
        ("both(~t, if (b) t else Text {n = 1});", "t else", "own.use-void"),
        ("see(t, take(~t));", "~t));", "own.access-overlap"),
    ):
        source = common + f"void f(~Text t, bool b) {{ {body} }}"
        exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, marker, code)


def diverging_range_bounds(exe: Path) -> None:
    common = "^ die() { for {} } "
    for op in ("..", "..="):
        for value in (f"0{op}die()", f"0{op}(if (b) {{ return; }} else {{ return; }})", f"0u8{op}die()", f"die(){op}3"):
            probe(exe, common + f"void f(bool b) {{ if b {{ auto range = {value}; }} }}")
        probe(exe, common + f"void f(bool b) {{ if b {{ for u8 x in 0{op}die() {{}} }} }}")
        for left, marker, code in (("(1 / 0)", "1 / 0", "type.literal-zero"), ("true", "true", "type.range-bounds")):
            source = common + f"void f(bool b) {{ if b {{ auto range = {left}{op}die(); }} }}"
            exact_error(run(exe, "--emit", "mir", "--literal-code", source), source, marker, code)


def independent_ownership_diagnostics(exe: Path) -> None:
    common = ("type Text { public u8 n; ~self {} } type Field { public u8 n; } type Box { public Field x; } "
              "void swap(u8! a, u8! b) {}\n")
    cases = (
        ("(ARR u8[3]! a, usize i) {\n swap(a[i]!, a[i]!); }", "own.access-overlap", "a!, i", "u8[3]! a, usize i"),
        ("(ARR Text t)\n ~t.n {}", "own.destructor-field", "~t", "~Text t"),
        ("(ARR Box b)\n ~b.x, ~b.x.n {}", "own.contract-overlap", "~b", "~Box b"),
    )
    for body, code, arguments, params in cases:
        for method in (False, True):
            prefix = "type ReceiverARG { public void f" if method else "void fARG"
            template = common + prefix + body.replace("ARR ", "self, " if method else "") + (" }" if method else "")
            ordinary = run(exe, "--emit", "mir", "--literal-code", template.replace("ARG", ""))
            expected = [(line, column, kind) for _, line, column, _, _, kind in diagnostics(ordinary)]
            check(len(expected) == 1 and expected[0][2] == code, ordinary.stderr.decode())
            generic = template.replace("ARG", "<type T>")
            for types in ((), ("u8",), ("u8", "u16"), ("u16", "u8")):
                source = generic
                for i, kind in enumerate(types):
                    source += (f"\nvoid use{i}(Receiver<{kind}> r, {params}) {{ r.f({arguments}); }}" if method
                               else f"\nvoid use{i}({params}) {{ f<{kind}>({arguments}); }}")
                output = run(exe, "--emit", "mir", "--literal-code", source)
                actual = [(line, column, kind) for _, line, column, _, _, kind in diagnostics(output)]
                check(actual == expected and b"Instantiated here" not in output.stderr, source + "\n" + output.stderr.decode())


def completeness_ownership(exe: Path) -> None:
    probe(exe, "type R { public u8 n; ~self {} } void f(bool again, ~R r) { for (; again; r = R {n = 2}) { ~r; continue; } }")
    probe(exe, "type R { public u8 n; ~self {} } void f(bool again, ~R r) { for again { ~r; } }", ("own.merge-state",))
    probe(exe, "type R { public u8 n; ~self {} } void f(~R r) { for { ~r; break; } u8 n = r.n; }", ("own.use-void",))
    probe(exe, "void f(~u8 x, bool b) { bool c = b && use(~x); bool d = false && use(~x); } bool use(~u8 x) => true;",
          ("own.merge-state",))
    probe(exe, "type R { public u8 n; } u8* f(R! r) => &r.n;")
    probe(exe, "type R { public u8 n; } u8* f(R r) => &r.n;", ("own.parameter-address",))
    probe(exe, "type R { public u8 n; } u8* f(~R r) => &r.n;", ("own.pointer-escape",))
    probe(exe, "type R { public u8 n; } u8* f(R! r) ~r.n => &r.n;", ("own.pointer-escape",))
    probe(exe, "type G { public u8 a, b; u8~>void f(self) ~self.a { yield self.b; } }", ("type.generator-contract",))
    probe(exe, "type R { ~self {} } enum E as void { Case(R) }", ("own.untagged-payload",))
    probe(exe, "enum E as void { Case(u8), ~self {} }", ("type.untagged-destructor",))
    probe(exe, "enum E as void { Case(u8), dup = void if false; }", ("type.untagged-dup",))

    uneven = "type R<type T> { public T* p; ~self {} public void change(~self, bool b) { if b { ~self.p; } } } "
    wrong = "type R<type T> { public T* p; ~self {} public void change(~self, ~R<T> other) { ~other.p; } } "
    for calls in ("", "void use(~R<u8> a, ~R<u16> b) { a.change(true); b.change(false); }"):
        probe(exe, uneven + calls, ("own.merge-state",))
    for calls in ("", "void use(~R<u8> a, ~R<u8> b) { a.change(~b); }"):
        probe(exe, wrong + calls, ("own.destructor-field",))
    guarded = "type R<type T> { public T* p; ~self {} public void change(~self, ~R<T> other) { if T == u8 { ~other.p; } } } "
    probe(exe, guarded)
    probe(exe, guarded + "void use(~R<u16> a, ~R<u16> b) { a.change(~b); }")
    probe(exe, guarded + "void use(~R<u8> a, ~R<u8> b) { a.change(~b); }", ("own.destructor-field",))

    merge_with_helper = "void use() {} void f<type T>(bool b, ~u8 n) { if b { ~n; } use(); }"
    for definition, calls, code in (
        ("u8 f<type T>(~u8 n) { ~n; return n; }", "f<u8>(1); f<u16>(2);", "own.use-void"),
        (merge_with_helper, "f<u8>(true, 1); f<u16>(false, 2);", "own.merge-state"),
        ("void f<type T>(bool b, ~u8 n) { if b { ~n; } if false {} }", "f<u8>(true, 1); f<u16>(false, 2);", "own.merge-state"),
        ("u8* f<type T>(u8 n) { return &n; }", "f<u8>(1); f<u16>(2);", "own.parameter-address"),
        ("u8* f<type T>(~u8 n) { return &n; }", "f<u8>(1); f<u16>(2);", "own.pointer-escape"),
    ):
        ordinary = run(exe, "--emit", "mir", "--literal-code", definition.replace("<type T>", "        "))
        expected = diagnostics(ordinary)
        check(len(expected) == 1 and expected[0][-1] == code, ordinary.stderr.decode())
        with_call = f"{definition} void test() {{ {calls} }}"
        variants = [(definition, False), (with_call, False)]
        if definition == merge_with_helper:
            variants.append((with_call, True))
        for source, has_std in variants:
            result = run(exe, "--emit", "mir", "--literal-code", source, shipped_std=has_std)
            check(diagnostics(result) == expected and b"Instantiated here" not in result.stderr, result.stderr.decode())

    dependent_void = "u8 f<type T>(~u8 n) { if T == u8 { ~n; } return n; }"
    probe(exe, dependent_void)
    probe(exe, dependent_void + " void use() { f<u16>(1); }")
    probe(exe, dependent_void + " void use() { f<u8>(1); }", ("own.use-void",))
    probe(exe, "u8 f<type T>(~u8 n) { if T == u8 { u8 other = 1; ~other; } ~n; return n; }", ("own.use-void",))
    probe(exe, "type Buf<type T> { T!* data; T* op[](self, usize i) => &self.data[i]; "
          "T!* op[]!(self!, usize i) => &self.data[i]!; void check(self!) { auto a = &self[0]; auto b = &self[1]!; } }")

    source = "enum R<type T, type E> { Ok(T), else: Err(E), Lost } R<u16,u32> f(~R<u8,u16> input) { u8 n = input else return auto; return Ok(n); }"
    fn, = (row for row in probe(exe, source) if row["function"] == "f")
    check(not any(op["op"] == "propagate-failure" for block in fn["blocks"] for op in block["instructions"]),
          "forwarding bypassed ordinary variant construction")
    probe(exe, "enum A { Ok(u8), else: Out } enum B { Ok(u8), else: Out } B f(A x) { u8 n = x else return auto; return Ok(n); }",
          ("type.unwrap-return",))


def corpus_file(exe: Path, root: Path, file: Path) -> tuple[int, int, int]:
    fixtures = module_fixtures(root)
    args: list[str | Path] = [*inputs_for(file), "--no-std", *standard_fixtures(file), fixtures]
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
    instances = {i["id"] for i in sem["instances"] if i["statements"] or i.get("forwarding")}
    emitted = {f["instance"] for f in rows if "instance" in f and "lambda" not in f}
    check(instances == emitted, f"{file}: missing or extra instantiations {instances ^ emitted}")
    return len(expected), len(instances), sum(f["complete"] for f in rows)


def callable_values(exe: Path) -> None:
    source = ROOT / "tools/run/callable_values.aoo"
    result = run(exe, "--emit", "mir", source)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    mir = [fn for fn in functions(result.stdout) if Path(fn["file"]) == source]
    check(mir and all(fn["complete"] for fn in mir), repr([fn["function"] for fn in mir if not fn["complete"]]))
    main = next(fn for fn in mir if fn["function"] == "main")
    symbols = {op["op"]: op for block in main["blocks"] for op in block["instructions"]
               if op["op"] in {"symbol.f", "symbol.id", "symbol.path"} and "instance" in op}
    check({"symbol.f", "symbol.id"} <= symbols.keys(), repr(symbols))
    for name, dest in (("symbol.f", "f"), ("symbol.id", "id")):
        check(any(fn["function"] == dest and fn.get("instance") == symbols[name]["instance"] for fn in mir), repr(symbols))
    invoke = [block["exit"] for fn in mir for block in fn["blocks"] if block["exit"]["op"] == "invoke"]
    check(invoke and all("target" not in call and "instance" not in call and call["inputs"]
                         and call["inputs"][0]["place"]["type"] == call.get("signature") for call in invoke), repr(invoke))

    probe(exe, "i32() leak() { i32 n = 42; return ([i32* p = &n] i32 () => *p) as auto; }",
          ("own.pointer-escape",))
    probe(exe, "type Holder { public i32() cb; } Holder leak() { i32 n = 42; "
          "i32() f = ([i32* p = &n] i32 () => *p) as auto; Holder h = {cb = dup f}; return h; }",
          ("own.pointer-escape",))
    probe(exe, "i32 test() { i32(~i32)! f = ([i32 n = 42] i32 (~i32 x) => n + x) as auto; "
          "return f(if (true) { ~f; break 1; } else 2); }", ("own.access-overlap",))
    probe(exe, "i32(i32) make(i32 n) => ([n] i32 (i32 x) => n + x) as auto; "
          "i32 main() { i32(i32)! f = make(40); return f(if (true) { f = make(4); break 2; } else 2); }",
          ("own.access-overlap",))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    exe = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    checks.run([
        task(grouped_call_mir, exe),
        task(statement_if, exe),
        task(self_assignments, exe),
        task(partial_void_contracts, exe),
        task(initialization_pages, exe),
        task(comptime_mutability, exe),
        task(callable_values, exe),
        task(packed_callables, exe),
        task(string_literal_instances, exe),
        task(pack_access_overlap, exe),
        task(comparisons, exe),
        task(completeness_ownership, exe),
        task(definition_ownership_paths, exe),
        task(generic_loop_posts, exe),
        isolated(never_arguments, exe, subdir="never-arguments"),
        isolated(forward_global_values, exe, subdir="forward-globals"),
        task(partial_address_and_indirect_overlap, exe),
        task(ownership_diagnostic_counts, exe),
        task(definition_owned_operations, exe),
        task(parametric_dup_ownership, exe),
        task(nested_argument_moves, exe),
        task(diverging_range_bounds, exe),
        task(independent_ownership_diagnostics, exe),
        task(focused, exe),
    ])
    files = sorted(TESTS.rglob("*.aoo"))
    results = checks.run(isolated(corpus_file, exe, file, label=file.relative_to(TESTS).as_posix())
                         for file in files)
    checks.finish()
    checked, specializations, complete = map(sum, zip(*results, strict=True))
    print(f"{len(files)} files, {checked} checked bodies, {specializations} concrete instances, {complete} complete MIR bodies.")
    print("MIR control flow, validation and initialization probes passed.")


if __name__ == "__main__":
    main()