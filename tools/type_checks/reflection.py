"""Check reflection decisions independently of the annotated design files."""

from pathlib import Path
from typing import NotRequired, TypedDict, cast

from stage_schema import records
from test_frontend import ROOT, check, diagnostic_messages, run
from type_checks.dump import TypeEntry


class SelectedMember(TypedDict):
    fieldElement: int


class HandleFact(TypedDict):
    kind: str
    ordinal: int
    member: NotRequired[SelectedMember]


class ReflectionFact(TypedDict):
    begin: int
    kind: str
    owner: int
    type: int
    value: NotRequired[int]
    item: NotRequired[str]
    namespace: NotRequired[str]
    handle: NotRequired[HandleFact]


class ReflectionRow(TypedDict):
    file: str
    types: list[TypeEntry]
    reflections: list[ReflectionFact]


def check_reflection_expansion_literals(executable: Path) -> None:
    choice = "enum Choice<type T> as u8 { Empty = 2, Value(T) = 9 }\n"
    loop = """
u32! total = 0;
for auto variant in SUBJECT:enum:variants { total += variant:tag as u32; }
return total;
"""
    cases = (
        ("first use", choice + f"u32 read() {{ {loop.replace('SUBJECT', 'Choice<u8>')} }}"),
        ("previous use", choice + f"u32 read() {{ Choice<u8> existing = Empty; {loop.replace('SUBJECT', 'Choice<u8>')} }}"),
        ("outside expansion", choice + "u8 read() => Choice<u8>:enum:variants[0]:tag;"),
        ("generic body", choice + f"u32 read<enum E>() {{ {loop.replace('SUBJECT', 'E')} }}\nu32 invoke() => read<Choice<void>>();"),
        ("fold", choice + "u32 read() => ...+'v(Choice<u8>:enum:variants'v:tag as u32);"),
        ("two instances", choice + f"u32 small() {{ {loop.replace('SUBJECT', 'Choice<u8>')} }}\n"
         f"u32 large() {{ {loop.replace('SUBJECT', 'Choice<u64>')} }}"),
        ("value parameter", "enum Flag<u8 N> as u8 { On = N, Off }\n"
         f"u32 read() {{ {loop.replace('SUBJECT', 'Flag<3>')} }}"),
        ("ordinary enum", "enum Plain as u8 { One = 1, Two = 2 }\n"
         f"u32 read() {{ {loop.replace('SUBJECT', 'Plain')} }}"),
        ("implicit tags", "enum Implicit<type T> { Empty, Value(T) }\n"
         f"u32 read() {{ {loop.replace('SUBJECT', 'Implicit<void>')} }}"),
        ("field default and array length", """type Trigger { public u8 field; }
type Record<type T> { public u8 number = 2 + 3; public T[2 + 1] items; }
u8 read() {
    u8! number = 0;
    for auto _field in Trigger:type:fields {
        Record<u8> entry = {items = [1, 2, 3]};
        #error_if(Record<u8>:type:fields[1]:Type:type:len != 3);
        number = entry.number;
    }
    return number;
}"""),
    )
    for label, source in cases:
        result = run(executable, "--emit", "mir", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, f"{label}: {result.stderr.decode()}")


def check_reflection_errors(executable: Path) -> None:
    declarations = ("type Point { u8 hidden; public u64 id; } enum E as u8 { A, B(u32) } "
                    "enum Other { A, B(u32) } enum Raw as void { V(u32), W(i32) } trait Draw {} "
                    "type Callback = []u64(u64); type Shared = u64(u64); type Iter = u8~>u8; "
                    "type Args<type T, usize N> {}\n")
    cases = (
        ("variants", "auto x = u64:enum:variants:len;", "type.enum-reflection", "not an enum"),
        ("is_named", "bool x = Draw:type:is_named;", "type.trait-reflection", "only has"),
        ("name", "auto x = u8*:type:name;", "type.reflection-name", "named subject"),
        ("len", "auto x = u8[]:type:len;", "type.array-reflection", "array type"),
        ("ElementType", "type X = Draw*:type:ElementType;", "type.array-reflection", "pointer to a type"),
        ("ElementTrait", "trait X = u8*:type:ElementTrait;", "type.reflection-prerequisite", "ElementTrait"),
        ("is_element_mutable", "bool x = u8*:type:is_element_mutable;", "type.reflection-prerequisite", "is_element_mutable"),
        ("params", "usize x = Iter:type:params:len;", "type.reflection-prerequisite", "params"),
        ("captures", "usize x = Shared:type:captures:len;", "type.reflection-prerequisite", "captures"),
        ("YieldType", "type X = Callback:type:YieldType;", "type.reflection-prerequisite", "YieldType"),
        ("tag_of", "auto x = Raw:enum:tag_of;", "type.enum-reflection", "has no tag"),
        ("tag", "auto x = Raw:V:tag;", "type.enum-reflection", "has no tag"),
        ("fields", "usize x = E:type:fields:len;", "type.fields-reflection", "compound type"),
        ("name", "auto x = Callback:type:params[0]:name;", "type.handle-item", "parameter handle"),
        ("Trait", "trait X = Args<u8, 4>:type:args[1]:Trait;", "type.handle-item", "argument handle"),
        ("Type", "type X = Args<u8, 4>:type:args[1]:Type;", "type.handle-item", "argument handle"),
        ("value", "usize x = Args<u8, 4>:type:args[0]:value;", "type.handle-item", "argument handle"),
        ("3", "auto x = (E:enum:variants[3]);", "type.pack-index", "compile-time index"),
        ("E:enum:variants[1]", "auto x = E:enum:variants[1](3);", "type.handle-value", "cannot be used as a value"),
        ("E:enum:variants[1]", "auto x = (E:enum:variants[1]);", "type.variant-payload", "one positional payload"),
        ("E:enum:variants[0]", "auto x = (E:enum:variants[0])(3);", "type.variant-payload", "payload-free variant"),
        ("(Other:enum:variants[0])", "void f(E e) { match e { (Other:enum:variants[0]) {} else {} }; }",
         "type.variant-pattern", "matched enum"),
        ("(E:enum:variants[0])(p)", "void f(E e) { match e { (E:enum:variants[0])(p) {} else {} }; }",
         "type.pattern-payload", "no payload"),
        ("(E:enum:variants[1])(p,q)", "void f(E e) { match e { (E:enum:variants[1])(p,q) {} else {} }; }",
         "type.pattern-payload", "one payload binding"),
        ("(E:enum:variants[1])()", "void f(E e) { match e { (E:enum:variants[1])() {} else {} }; }",
         "type.pattern-payload", "one payload binding"),
        ("E:enum:variants[0]", "void f(E e) { match e { E:enum:variants[0] {} else {} }; }",
         "type.variant-pattern", "matched enum"),
        ("Point:hidden", "u8 f(Point x) => x.(Point:hidden);", "type.private-field", "private here"),
        ("E:A", "u64 f(Point x) => x.(E:A);", "type.field-handle", "requires a field handle"),
        ("E:enum:variants[0]", "type X = type(E:enum:variants[0]);", "type.handle-value", "cannot be used as a value"),
        ("E:enum:variants[0]", "E f() => E:enum:variants[0];", "type.handle-value", "cannot be used as a value"),
        ("v(3)", "void f() { for auto v in E:enum:variants { if v:PayloadType != void { auto x = v(3); } } }",
         "type.handle-value", "cannot be used as a value"),
        ("type;", "auto x = u8:type;", "type.reflection-item", "Write an item"),
        ("Fields", "void f<type T>() { bool t = u8:type:Fields == 0; }", "resolve.reflection-item", "no item named"),
        ("Absent", "void generic<type T>(T t) { for auto f in T:type:fields { auto n = f:Absent; } }",
         "type.handle-item", "field handle"),
        ("auto item", "void f() { for auto item in E:enum:variants! {} }", "type.pack-iteration", "inferred compile-time"),
        ("u8 item", "void f() { for u8 item in E:enum:variants {} }", "type.pack-iteration", "inferred compile-time"),
        ("args", "auto x = u8[]:type:args:len;", "type.reflection-name", "named subject"),
        ("module", "auto x = u8[]:type:module;", "type.reflection-name", "named subject"),
        ("TagType", "type X = u8:enum:TagType;", "type.enum-reflection", "not an enum"),
        ("is_named", "bool x = u8:trait:is_named;", "type.trait-reflection", "requires a trait"),
        ("name", "type Tup<type... Ts> [ public Ts... items; ] auto x = Tup<u16>:type:fields[0]:name;",
         "type.field-name", "field pack has no name"),
        ("name", "trait A {} trait B {} trait Both = A | B; auto x = Both:trait:name;",
         "type.reflection-name", "named subject"),
        ("E:enum:variants'v(3)", "void sink<type... Ts>(Ts... values) {} void f() { sink(...'v(E:enum:variants'v(3))); }",
         "type.handle-value", "cannot be used as a value"),
        ("G<u16>:B", "enum G<type T> { A, B(T) } void f(G<u8> e) { match e { G<u16>:B(p) {} else {} }; }",
         "type.variant-pattern", "matched enum"),
    )
    for marker, source, code, cause in cases:
        result = run(executable, "--emit", "mir", "--literal-code", declarations + source)
        errors = [(int(match[2]), int(match[3]), match[7], text)
                  for match, text in diagnostic_messages(result) if match[6] == "error"]
        expected = (2, source.index(marker) + 1, code)
        check(result.returncode == 1 and len(errors) == 1 and errors[0][:3] == expected and cause in errors[0][3],
              f"{source}\n{result.stderr.decode()}")
    no_return = run(executable, "--emit", "mir", "--literal-code", "type Ends = []^(); bool diverges = Ends:type:ReturnType == ^;")
    check(no_return.returncode == 0 and not no_return.stderr, no_return.stderr.decode())
    expanded = ("enum Color { Red, Green } void sink<type... Ts>(Ts... values) {} "
                "void f(Color c) { sink(...'v(match c { Color:enum:variants'v => 1; else => 0; })); }")
    result = run(executable, "--emit", "mir", "--literal-code", expanded)
    errors = [(int(match[3]), match[7]) for match, _ in diagnostic_messages(result)]
    check(result.returncode == 1 and errors == [(expanded.index("Color:enum:variants") + 1, "type.variant-pattern")] * 2,
          result.stderr.decode())
    header = ROOT / "tools/fixtures/c-interop.h"
    for item in ("size", "align"):
        source = f'import "C":FILE;\nusize value = FILE:type:{item};'
        result = run(executable, "--emit", "types", "--literal-code", source, header)
        result_codes = [(int(match[2]), int(match[3]), match[7]) for match, _ in diagnostic_messages(result)]
        check(result.returncode == 1 and result_codes == [(2, source.rindex(item) - source.index("\n"), "type.c-incomplete")], result.stderr.decode())
    check_reflection_fix_diagnostics(executable)
    check_reflection_definition_checks(executable)


def check_reflection_fix_diagnostics(executable: Path) -> None:
    declarations = ("enum E { A, B } enum Maybe<type T> { Some(T), None } type M = Maybe<void>;\n"
                    "type X { public u8 n; private u16 hidden; } type Alias = X; type Y { public u8 n; }\n"
                    "u8 ordinary(E value) => 0; u8 tags<type... Ts>(Ts... values) => E:enum:tag_of(...values);\n")
    cases = (
        ("None(v)", "i32 f(M m) => match m { Some(v) => 0; None(v) => 1; };",
         "type.pattern-payload", "no payload"),
        ("dup v;", "void f() { M! m = M:Some; match m { Some(v) { m = M:None; dup v; } None {} }; }",
         "own.ended-binding", "payload view ended"),
        ("wrong", "u8 f(E e) => E:enum:tag_of(wrong := e);", "type.argument-name", "No parameter"),
        ("wrong", "u8 f(E e) => ordinary(wrong := e);", "type.argument-name", "No parameter"),
        ("e!", "u8 f() { E! e = E:A; return E:enum:tag_of(e!); }", "own.view-marker", "immutable view"),
        ("e!", "u8 f() { E! e = E:A; return ordinary(e!); }", "own.view-marker", "immutable view"),
        ("n)", "u8 f(u8 n) => E:enum:tag_of(n);", "type.mismatch", "Expected `E`"),
        ("x:hidden", "u16 f(X x) => x.(x:hidden);", "type.private-field", "private here"),
        ("y:n", "u8 f(X x, Y y) => x.(y:n);", "type.field-handle", "receiver's type"),
        ("len", "usize count = E:enum:variants:len<u8>;", "type.argument-count", "no compile-time arguments"),
        ("len", "void f<type T>() { usize count = X:type:fields:len<5>; }", "type.argument-count", "no compile-time arguments"),
        ("len", "type Count = E:enum:variants:len<u8>;", "type.argument-count", "no compile-time arguments"),
        ("3", "void f<type T>() { auto n = E:enum:variants[3]:tag; }",
         "type.pack-index", "compile-time index"),
        ("3", "void f<type T>() { auto n = E:enum:variants[3]:tag; } void g() { f<u8>(); }",
         "type.pack-index", "compile-time index"),
        ("1 + 2", "void f<type T>() { type Part = Alias:type:fields[1 + 2]:Type; }",
         "type.pack-index", "compile-time index"),
        ("type:is_pack", "void f<type... Ts>() { bool n = Ts:type:is_pack; }", "type.pack-item", "only has"),
        ("type:is_pack", "void f<type... Ts>() { bool n = Ts:type:is_pack; } void g() { f<u8>(); }",
         "type.pack-item", "only has"),
        ("type:is_pack", "void f() { bool n = E:enum:variants:type:is_pack; }", "type.pack-item", "only has"),
        ("is_pack", "void f<type T>() { bool n = X:type:is_pack; }", "resolve.reflection-item", "no item named"),
    )
    for marker, source, code, cause in cases:
        result = run(executable, "--emit", "mir", "--literal-code", declarations + source)
        messages = [(int(match[2]), int(match[3]), match[7], message)
                    for match, message in diagnostic_messages(result) if match[6] == "error"]
        expected = (4, source.rindex(marker) + 1, code)
        check(result.returncode == 1 and len(messages) == 1 and messages[0][:3] == expected
              and cause in messages[0][3], f"{source}\n{result.stderr.decode()}")
    for arguments, marker, cause in (("", "(...values)", "missing an argument"),
                                     ("E:A, E:B", "...values", "too many arguments")):
        result = run(executable, "--emit", "mir", "--literal-code", declarations + f"u8 f() => tags({arguments});")
        errors = [(int(match[2]), int(match[3]), match[7], message)
                  for match, message in diagnostic_messages(result) if match[6] == "error"]
        check(result.returncode == 1 and len(errors) == 1
              and errors[0][:3] == (3, declarations.splitlines()[2].index(marker) + 1, "type.argument-count")
              and cause in errors[0][3], result.stderr.decode())

    cases_that_defer = (
        "u8 f<usize I>() => E:enum:variants[I]:tag; u8 g() => f<1>();",
        "type Tag = (E:A):enum:TagType; Tag f() => E:A:tag;",
        "type Tag = (E:enum:variants[0]):enum:TagType; Tag f() => E:A:tag;",
        "void f<type T>() if false { auto n = E:enum:variants[3]:tag; }",
        "void f<type T>() { if false { auto n = E:enum:variants[3]:tag; } }",
        "void f<type T>() { if T == u8 { auto n = E:enum:variants[3]:tag; } } void g() { f<u16>(); }",
        ("void sink<type... Ts>(Ts... values) {} "
         "void f<usize... Is>() { sink(...(E:enum:variants[3]:tag + Is as u8)); } void g() { f<>(); }"),
    )
    for source in cases_that_defer:
        result = run(executable, "--emit", "mir", "--literal-code", declarations + source)
        check(result.returncode == 0, f"{source}\n{result.stderr.decode()}")


def check_reflection_definition_checks(executable: Path) -> None:
    declarations = ("enum E as u16 { A = 9, B = 13 } enum Payload { A(u8), B } type Empty {}\n"
                    "type P { public u8 x; } type Hidden { u16 hidden; } type One { public u8 x; }\n"
                    "type S { public Hidden p; private P q; } type Rows<type... Ts> [ public Ts... items; ] "
                    "type ArrayRow { public u8[1] items; } "
                    "P make(u8 x) => {x = x};\n")
    index_code = "type.pack-index"
    index_cause = "compile-time index"
    cases = [
        ("enum", "void f<type T>() { for auto v in T:enum:variants { type Tag = v:enum:TagType; } } void g() { f<E>(); }",
         "type.handle-item", "namespace"),
        ("(v)", "void f<enum T>() { for auto v in T:enum:variants { type Tag = (v):enum:TagType; } } void g() { f<Payload>(); }",
         "type.variant-payload", "one positional payload"),
        ("2", "void f<type T>() { for auto v in One:type:fields { auto x = E:enum:variants[2]:tag; } }", index_code, index_cause),
        ("3", "void f<type T>() { for auto v in T:type:fields { auto x = E:enum:variants[3]:tag; } } void g() { f<One>(); }",
         index_code, index_cause),
        ("3", "void f() { for auto v in One:type:fields { auto x = E:enum:variants[3]:tag; } }", index_code, index_cause),
        ("3", "void f<type T>() { for auto v in Empty:type:fields { auto x = E:enum:variants[2]:tag; } auto y = E:enum:variants[3]:tag; }",
         index_code, index_cause),
        ("2", "void f<type T>() { for auto v in One:type:fields { for auto w in E:enum:variants { auto x = E:enum:variants[2]:tag; } } }",
         index_code, index_cause),
        ("2", "void f<type T>() { for auto v in E:enum:variants[2]:type:fields {} }", index_code, index_cause),
        ("2", "void f<type T>(Rows<u8> p) { for auto v in p.items { auto x = E:enum:variants[2]:tag; } }", index_code, index_cause),
        ("2", "void f<type T>(ArrayRow p) { for auto v in p.items { auto x = E:enum:variants[2]:tag; } }", index_code, index_cause),
        ("i]", "void f<type T>() { usize i = 2; if i == 2 { auto x = E:enum:variants[i]:tag; } }", index_code, index_cause),
        ("i]", "void f<type T>(usize i) { auto x = E:enum:variants[i]:tag; }", index_code, index_cause),
        ("i]", "void f<type T>(usize i) { auto x = E:enum:variants[i]:tag; } void g(usize i) { f<u8>(i); f<u16>(i); }",
         index_code, index_cause),
        ("i]", "void f<type T>() { usize i = T:type:size; auto x = E:enum:variants[i]:tag; } void g() { f<u8>(); f<u16>(); }",
         index_code, index_cause),
        ("q:", "void f(S s) { type X = s.q:x:Type; }", "type.private-field", "private"),
        ("missing", "void f(S s) { type X = s.missing:x:Type; }", "type.unknown-member", "does not declare"),
        ("missing", "type X = make(1):missing:Type;", "resolve.type-member", "no type member"),
        ("missing", "void f(S s) { type X = s.p:missing:Type; }", "resolve.type-member", "no type member"),
        ("()", "type X = make():x:Type;", "type.argument-count", "missing an argument"),
    ]
    for kind, suffix in (("", ""), ("<type T>", ""), ("<type T>", " void g(One p) { f<u8>(p); }")):
        head = f"void f{kind}(One p) {{ "
        for body, marker in (
            ("auto x = p:type:fields[1]:index;", "1"),
            ("type X = type(p):type:fields[1]:Type;", "1"),
            ("type Alias = One; Alias local = {x = 0}; type X = local:type:fields[2]:Type;", "2"),
            ("usize step = 1; { usize i = step + 1; auto x = E:enum:variants[i]:tag; }", "i]"),
        ):
            cases.append((marker, head + body + " }" + suffix, index_code, index_cause))

    for marker, source, code, cause in cases:
        result = run(executable, "--emit", "mir", "--literal-code", declarations + source)
        messages = [(int(match[2]), int(match[3]), match[7], message)
                    for match, message in diagnostic_messages(result) if match[6] == "error"]
        expected = (4, source.rindex(marker) + 1, code)
        check(result.returncode == 1 and len(messages) == 1 and messages[0][:3] == expected
              and cause in messages[0][3], f"{source}\n{result.stderr.decode()}")

    for source in (
        "void f<type T>() { usize i = T:type:size; auto x = E:enum:variants[i]:tag; }",
        "void f<type T>() { for auto field in T:type:fields { auto x = E:enum:variants[2]:tag; } }",
        "void f<type T>() { for auto field in Empty:type:fields { auto x = E:enum:variants[2]:tag; } }",
        "void f<type T>(Rows<> p) { for auto v in p.items { auto x = E:enum:variants[2]:tag; } }",
        "void f<type... Ts>(Rows<...Ts> p) { for auto v in p.items { auto x = E:enum:variants[2]:tag; } }",
        "void f<type T>() { usize i = 2; if false { auto x = E:enum:variants[i]:tag; } }",
        "void f<type T>() { usize i = 2; if i == 1 { auto x = E:enum:variants[i]:tag; } }",
        "void f<type T>() if false { usize i = 2; auto x = E:enum:variants[i]:tag; }",
        "void f<type T>() { { usize i = 2; } { usize i = 0; auto x = E:enum:variants[i]:tag; } }",
        "void f(S s) { type X = s.p:hidden:Type; X value = 7u16; }",
    ):
        result = run(executable, "--emit", "mir", "--literal-code", declarations + source)
        check(result.returncode == 0, f"{source}\n{result.stderr.decode()}")


def check_reflection_records(executable: Path, root: Path) -> None:
    source = ("type Pair<type... Ts> [ public u8 head; public Ts... items; ]\n"
              "enum E as u8 { A, B(u32) = 7 }\n"
              "trait Draw {}\n"
              "type Field = Pair<u16, u32>:type:fields[2]:Type;\n"
              "u8 tag = E:enum:variants[1]:tag;\n"
              "usize count = Pair<u16, u32>:type:fields:len;\n"
              "auto name = Draw*:type:ElementTrait:trait:name;")
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    raw, = records("types", result.stdout)
    row = cast(ReflectionRow, raw)
    facts = {fact["begin"]: fact for fact in row["reflections"] if "item" in fact}
    types = {entry["id"]: entry["spelling"] for entry in row["types"]}
    field = facts[source.index(":Type") + 1]
    assert "handle" in field and "member" in field["handle"]
    check(field["kind"] == "type" and types[field["type"]] == "u32" and field["handle"]["ordinal"] == 2
          and field["handle"]["member"]["fieldElement"] == 1 and types[field["owner"]] == "Pair<u16, u32>", repr(field))
    tag = facts[source.index(":tag") + 1]
    assert "handle" in tag and "value" in tag
    check(tag["kind"] == "value" and tag["handle"]["kind"] == "variant" and types[tag["value"]] == "7u8", repr(tag))
    length = facts[source.index(":len") + 1]
    check(types.get(length.get("value", -1)) == "3usize", repr(length))
    trait = facts[source.index(":ElementTrait") + 1]
    check(trait["kind"] == "trait" and types[trait["type"]] == "Draw", repr(trait))
    name = facts[source.index(":name") + 1]
    check(name.get("namespace") == "trait" and types.get(name.get("value", -1)) == "u8[4] [68, 114, 97, 119]", repr(name))

    first = root / "first.aoo"
    second = root / "second.aoo"
    for path, field_type in ((first, "u8"), (second, "u32")):
        path.write_text(f"module local; type Same {{ public {field_type} x; }} trait Draw {{}} "
                        "auto name = Same:type:name; auto path = Same:type:module; "
                        "auto traitPath = Draw:trait:module; type X = Same:x:Type;",
                        encoding="utf-8")
    for inputs in ((first, second), (second, first)):
        result = run(executable, "--emit", "types", *inputs)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
        rows = records("types", result.stdout)
        owners: set[int] = set()
        trait_owners: set[int] = set()
        expected = {"first.aoo": "u8", "second.aoo": "u32"}
        for raw in rows:
            row = cast(ReflectionRow, raw)
            types = {entry["id"]: entry["spelling"] for entry in row["types"]}
            items = {fact["item"]: fact for fact in row["reflections"] if "item" in fact and "namespace" not in fact}
            modules = [fact for fact in row["reflections"] if fact.get("item") == "module"]
            field = items["Type"]
            owners.add(field["owner"])
            trait_owners.update(fact["owner"] for fact in modules if fact.get("namespace") == "trait")
            check(types[field["owner"]] == "local:Same" and types[field["type"]] == expected[Path(row["file"]).name]
                  and all(types.get(fact.get("value", -1)) == "u8[5] [108, 111, 99, 97, 108]" for fact in modules), repr(row["reflections"]))
        check(len(owners) == len(trait_owners) == 2, "Private declarations shared a reflected owner")