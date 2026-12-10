"""Check the program type table, function signatures and contextual expression types."""

import argparse
import json
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import NotRequired, TypedDict, cast

from test_frontend import check, diagnostics, run
from test_modules import write


class Options(argparse.Namespace):
    executable: Path


class Expression(TypedDict):
    begin: int
    end: int
    type: int
    constantBits: NotRequired[str]
    instance: NotRequired[int]


class TypeEntry(TypedDict):
    id: int
    spelling: str


class Instance(TypedDict):
    id: int
    arguments: list[int]
    signature: int
    expressions: list[Expression]


class Dump(TypedDict):
    file: str
    expressions: list[Expression]
    types: list[TypeEntry]
    instances: list[Instance]


def check_cases(executable: Path) -> None:
    cases: list[tuple[str, str | None, str]] = [
        ("type A { public u16 owner; public bool count; } u16 f(A a) { auto {o = owner, count} = a; return o; }", None, ""),
        ("type A { public: u16 owner; bool count; } u8 f(A a) { auto! {o = owner, count} = a; return o; }",
         "type.mismatch", "o;"),
        ("type A { public u8 owner; } void f(A a) { auto {o = missing} = a; }", "type.destructuring-field", "missing"),
        ("type A { u8 key; } void f(A a) { auto {visible = key} = a; }", "type.private-field", "key}"),
        ("type A { private u8 key; } type A { u8 read(A a) { auto {local = key} = a; return local; } }", None, ""),
        ("type A { public: private u8 key; u16 id; } u16 f(A a) { auto {v = id} = a; return v; }", None, ""),
        ("type A { public: private u8 key; } void f(A a) { auto {k = key} = a; }", "type.private-field", "key}"),
        ("type A { public u8 get() => 1; } void f(A a) { auto {method = get} = a; }", "type.destructuring-field", "get}"),
        ("void f(u8 a) { auto {o = owner} = a; }", "type.destructuring-source", "a;"),
        ("T id<type T>(T x) => x; u8 n = id<u8>(300);", "type.literal-range", "300"),
        ("T id<type T>(T x) => x; u16 n = id<u16>(300); u8 m = id<u8>(255);", None, ""),
        ("T pick<type T>(T x, T y) => x; auto a = pick(1, 2u16); auto b = pick(2u16, 1);", None, ""),
        ("T pick<type T>(T x, T y) => x; auto a = pick(1u8, 2u16);", "type.deduction-conflict", "2u16"),
        ("T pick<type T>(T x, T y) => x; auto a = pick<u16>(1u8, 2u16);", "type.mismatch", "1u8"),
        ("T id<type T>(T x) => x; auto n = id(1);", "type.deduction-missing", "id(1)"),
        ("T id<type T>(T x) => x; u8 n = id(1); u64 m = id(1u32);", None, ""),
        ("T id<type T := u8>(T x) => x; auto n = id(300);", "type.literal-range", "300"),
        ("T id<type T := u8>(T x) => x; u16 n = id(300);", None, ""),
        ("T id<type T>(T x) => x; u8 n = id<T := u8>(1);", None, ""),
        ("T id<type T>(T x) => x; auto n = id<3>(1);", "type.argument-type", "3>"),
        ("T constant<type T>() { type A = T; A x = 300; return x; } u16 a = constant(); u8 b = constant();", "type.literal-range", "300"),
        ("T id<type T>(T x) => x; u32 ch = id('A'); auto bytes = id(\"abc\");", None, ""),
        ("T f<type T>(T x) => f(x); u8 n = f(1);", None, ""),
        ("T id<type T>(T x) => x; T other<type T>(T x) => id<T>(x); u16 n = other(1);", None, ""),
        ("T make<type T>() => 1; T id<type T>(T x) => x; u8 n = id(make());", None, ""),
        ("T id<type T>(T x) => x; auto n = id(id(1u8));", None, ""),
        ('T id<type T>(T x) => x; auto s = id(id("abc"));', None, ""),
        ("T make<type T := u16>() => 1; T id<type T>(T x) => x; auto n = id(make());", None, ""),
        ("T make<type T := u8>() => 300; u16 n = make<auto>();", "type.literal-range", "300"),
        ("U make<type T := u16, type U := T>() => 300; auto n = make();", None, ""),
        ("T* first<type T>(T[] xs) => &xs[0]; u8!* head(u8![] xs) => first(xs);", None, ""),
        ("T* first<type T>(T[] xs) => &xs[0]; u8* head(u8[2] xs) => first(xs);", "type.mismatch", "xs);"),
        ("T*? find<type T>(T*? p) => p; void f(u8* p) { find(p); }", "type.mismatch", "p);"),
        ("T!* make<type T>() { for {} } type Node {} Node*? n = make();", None, ""),
        ("T[2] f<type T>(T[2] x) => x; u16[2] g(u16[2] x) => f(x);", None, ""),
        ("U apply<type T, type U>(T x, []U(T) f) => f(x); auto n = apply(1u8, [] u16 (u8 v) => v);", None, ""),
        ("T id<type T>(T x) => x; enum E { A, B(u8) } E e = id(B(255));", None, ""),
        ("T id<type T>(T x) => x; u8[2] xs = id([1, 300]);", "type.literal-range", "300"),
        ("T shift<type T>(T x) => x << 8; auto a = shift(1u16); auto b = shift(1u8);", "type.literal-shift", "8;"),
        ("T id<type T>(T x) => x; T wrap<type T := u8>(T x) => x; auto a = wrap(id(1));", None, ""),
        ("T id<type T>(T x) => x; u8[2] f() => id<u8[2]>([1, 2]);", None, ""),
        ("T id<type T>(T x) => x; u8[2] f() => id<u8[2]>([1, 300]);", "type.literal-range", "300"),
        ("T id<type T>(T x) => x; u8!* f(u8!* x) => id<u8!*>(x);", None, ""),
        ("void f<type T>() {} void g() { f<u16(u8)>(); f<u16..u16>(); }", None, ""),
        ("void f<type T>() { f<T*>(); } void g() { f<u8>(); }", "type.instantiation-depth", "f<T*>"),
        ("T f<type T>(T x) => g<T>(x); T g<type T>(T x) => f<T>(x); u16 n = f(300);", None, ""),
        ("u16 f(u8 v) => v;", None, ""),
        ("u8 f(u8 v) => g(v); u8 g(u8 v) => f(v);", None, ""),
        ("u8 f(u8 v) => v; u16 g() => f(300) + 1;", "type.literal-range", "300"),
        ("u16 f(u16 v) => v + 1;", None, ""),
        ("type S { u8 n; } bool f(S x) => x.n;", "type.mismatch", "x.n"),
        ("u8 f(bool flag) => if (flag) 3 else 300;", "type.literal-range", "300"),
        ("u8 f(u16 v) { return v; }", "type.mismatch", "v;"),
        ("void f() { return true; }", "type.mismatch", "true"),
        ("u8 f() { return; }", "type.return-value", "return"),
        ("^ f() { return; }", "type.noreturn", "return"),
        ("void f() {} void g() => f();", None, ""),
        ("bool a = false; u8 b = a;", "type.mismatch", "a;"),
        ("u8 f(u16 x) => 1; u8 g(u8 x) => f(x);", "type.mismatch", "x);"),
        ("u16 f(u16 x) => x; u16 g(u8 x) => f(x as u16);", None, ""),
        ("void f(u8 x, bool y := true) {} void g() { f(x := 5); f(1, auto); }", None, ""),
        ("void f(u8 x := 1) {} void g() { f(); }", "type.argument-count", "();"),
        ("void f(u8 x) {} void g() { f(auto); }", "type.argument-default", "auto"),
        ("void f(u8 x) {} void g() { f(bad := 1); }", "type.argument-name", "bad"),
        ("void f(u8 x) {} void g() { f(x := 1, x := 2); }", "type.duplicate-argument", "x := 2"),
        ("void f() { u8 x = 1; x(); }", "type.not-callable", "x();"),
        ("bool f() => unknown();", "type.unknown-name", "unknown"),
        ("type A = B; type B = A;", "type.declaration-cycle", "type A"),
        ("void f() { type Byte = u8; Byte x = 255; }", None, ""),
        ("u8 f() { u8 x = 255; return x; }", None, ""),
        ("i8 low = -128; u64 high = 0xffff'ffff'ffff'ffff;", None, ""),
        ("i8 low = -129;", "type.literal-range", "-129"),
        ("u64 high = 18446744073709551616;", "type.literal-range", "184467"),
        ("u16 x = 256u8;", "type.literal-range", "256"),
        ("auto x = 1;", "type.literal-type", "1"),
        ("u8 sum = 200 + 100;", "type.literal-range", "200"),
        ("u8 sum = (200 + 100) - 45;", None, ""),
        ("u8[(1 << 5) / 16] a = [1, 2];", None, ""),
        ("u8[2u64] a = [1, 2];", None, ""),
        ("i16..i16 r = (0 - 1)..(127 + 1);", None, ""),
        ("auto r = (0 - 1)..(1 << 63);", "type.literal-range", "(1 <<"),
        ("void f(u8* p) { auto s = p[(0 - 1)..(127 + 1)]; }", None, ""),
        ("u8 s = 1i8 << (2 * 4);", "type.literal-shift", "(2 *"),
        ("u8 whole = 8 / 2; f32 half = 7 / 2;", None, ""),
        ("u8 fraction = 7 / 2;", "type.literal-type", "7"),
        ("auto sum = 1 + 2;", "type.literal-type", "1"),
        ("u8 integralFloat = 0.5 * 2;", "type.literal-type", "0.5"),
        ("u8 rest = 7 / 2 % 2;", "type.literal-integer", "7"),
        ("f32 bottom = 1 / (1 << 150);", "type.literal-range", "1 /"),
        ("f32 top = (1 << 128) - (1 << 103);", "type.literal-range", "(1"),
        ("u8 inverted = !0;", "type.literal-width", "!0"),
        ("f64 invalid = 1 / (5 - 5);", "type.literal-zero", "1 /"),
        ("u64 big = 1 << 40; i8 low = -64 * 2;", None, ""),
        ("u8 value = (1 << 1024) / (1 << 1024);", None, ""),
        ("u16 value = 7 << (1 - 2);", "type.literal-shift", "7"),
        ("bool cmp = (1 / 0) < 8;", "type.literal-zero", "1 /"),
        ("u8 f(u8 x) => x; u8 g() => f(100 + 200);", "type.literal-range", "100"),
        ("u8 f() => (2 * 150) as u8;", "type.literal-range", "(2"),
        ("void f(u8[2] xs) { u8 x = xs[0 - 1]; }", "type.literal-range", "0 -"),
        ("auto x = 255u8; auto y = true;", None, ""),
        ("f32 x = 3; f64 y = 5e-324; u32 z = 0x10f32;", None, ""),
        ("f32 x = 1e-50;", "type.literal-range", "1e-50"),
        ("u16 x = 1.5;", "type.literal-type", "1.5"),
        ('u16[2] face = "😀"; u32 ch = \'中\';', None, ""),
        ('u16[1] face = "😀";', "type.mismatch", '"'),
        ('u16[auto] x = "中";', None, ""),
        ('u16 ch = \'😀\';', "type.literal-encoding", "'"),
        ('u16[1] x = "\\x41";', "type.literal-encoding", '"'),
        ("u8*? f(u8!* p) => p;", None, ""),
        ("u8!* f(u8* p) => p;", "type.mismatch", "p;"),
        ("u8*? f() => void;", None, ""),
        ("enum E { A, B(u8) } E f() => B(255); E g() => E:A;", None, ""),
        ("enum E { A, B(u8) } E f() => B(300);", "type.literal-range", "300"),
        ("enum E { A } E f(u8 A) => A;", "type.ambiguous-variant", "A;"),
        ("type T { u8 n; } T f() => T { n = 300 };", "type.literal-range", "300"),
    ]
    for source, code, marker in cases:
        result = run(executable, "--literal-code", source)
        actual = [(c, d) for _, _, c, _, _, d in diagnostics(result)]
        expected = [] if code is None else [(source.index(marker) + 1, code)]
        check(actual == expected and result.returncode == int(code is not None),
              f"{source}: expected {expected}, got {result.stderr.decode()}")
        check(not result.stdout, "default type analysis wrote a dump")


def check_exact_values(executable: Path) -> None:
    cases = [
        ("f32", "0.1 + 0.2", 0x3E99999A),
        ("f64", "0.1 + 0.2", 0x3FD3333333333333),
        ("bool", "0.1 + 0.2 == 0.3", 1),
        ("bool", "(1 << 300) + 1 > (1 << 300)", 1),
        ("f32", "1 + 1 / (1 << 24)", 0x3F800000),
        ("f32", "1 + 3 / (1 << 24)", 0x3F800002),
        ("f32", "1 + 1 / (1 << 24) + 1 / (1 << 100)", 0x3F800001),
        ("f32", "3 / (1 << 150)", 2),
        ("f64", "0x1p-1074", 1),
        ("f64", "0x1.fffffffffffffp1023", 0x7FEFFFFFFFFFFFFF),
        ("i64", "-((1 << 80) >> 17)", 1 << 63),
        ("u64", "(1 << 64) - 1", (1 << 64) - 1),
        ("u8", "(0x10000000000000000 & -1) >> 64", 1),
        ("i8", "(-9 >> 2) | (0b10 ^ 0o2)", 0xFD),
        ("i8", "-5 % 3", 0xFE),
        ("f32", "(0.5 * 2) << 1", 0x40000000),
    ]
    source = "\n".join(f"{target} n{i} = {expr};" for i, (target, expr, _) in enumerate(cases))
    result = run(executable, "--dump", "types", "--literal-code", source)
    check(result.returncode == 0, result.stderr.decode())
    file = cast(Dump, json.loads(result.stdout))
    types = {entry["id"]: entry["spelling"] for entry in file["types"]}
    values = {(e["begin"], e["end"]): (types[e["type"]], e.get("constantBits")) for e in file["expressions"]}
    offset = 0
    for i, (target, expr, bits) in enumerate(cases):
        begin = offset + len(f"{target} n{i} = ")
        check(values[begin, begin + len(expr)] == (target, hex(bits)), f"unexpected folded value for {expr}")
        offset = begin + len(expr) + 2


def check_numeric_corpus(executable: Path) -> None:
    path = Path(__file__).resolve().parents[1] / "tests" / "lexical" / "numeric_literals.aoo"
    result = run(executable, path)
    actual = {line for _, line, _, _, _, code in diagnostics(result) if code.startswith(("lex.", "parse.", "type."))}
    expected = {line for line, source in enumerate(path.read_text(encoding="utf-8").splitlines(), 1) if "// Error:" in source}
    check(actual == expected, f"{path.name}: missing {expected - actual}, unexpected {actual - expected}")


def check_nominal_types(executable: Path, root: Path) -> None:
    left = write(root, "left.aoo", "module left; export type T {} export T id(T x) => x;")
    right = write(root, "right.aoo", "module right; export type T {}")
    exports = write(root, "exports.aoo", "module api; export left:{T, id};")
    source = "import api:{T as A, id}; import right:T as B; A good(A x) => id(x); A bad(B x) => id(x);"
    caller = write(root, "caller.aoo", source)
    for order in ((caller, left, right, exports), (exports, right, left, caller)):
        result = run(executable, "--dump", "types", *order)
        errors = [(p, c, code) for p, _, c, _, _, code in diagnostics(result)]
        check(errors == [(str(caller), source.rindex("x);") + 1, "type.mismatch")], result.stderr.decode())
        check(result.returncode == 1, "invalid call succeeded")
        names = run(executable, "--dump", "names", *order)
        check(names.returncode == 0, "an earlier dump entered the type checker")


def check_generic_instances(executable: Path, root: Path) -> None:
    definition = "module lib; export T id<type T>(T x) { type A = T; A local = 7; return x; }"
    lib = write(root, "lib_generic.aoo", definition)
    api = write(root, "api_generic.aoo", "module api; export lib:id;")
    source = "import api:id as f; import module lib; u8 a = f<u8>(255); u16 b = lib:id<u16>(300); u8 c = f(1); u64 wide = f(1u8);"
    user = write(root, "use_generic.aoo", source)
    for order in ((user, lib, api), (api, lib, user)):
        result = run(executable, "--dump", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        files = {f["file"]: f for f in (cast(Dump, json.loads(row)) for row in result.stdout.splitlines())}
        provider, caller = files[str(lib)], files[str(user)]
        spellings = {entry["id"]: entry["spelling"] for entry in provider["types"]}
        instances = {spellings[item["arguments"][0]]: item for item in provider["instances"]}
        check(len(provider["instances"]) == 2 and set(instances) == {"u8", "u16"}, "wrong specialization set")
        check(not caller["instances"], "specialization attached to the caller's file")
        calls = {source[e["begin"]:e["end"]]: e for e in caller["expressions"]}
        for text, name in (("f<u8>(255)", "u8"), ("lib:id<u16>(300)", "u16"), ("f(1)", "u8"), ("f(1u8)", "u8")):
            instance = instances[name]
            check(calls[text].get("instance") == instance["id"] and spellings[calls[text]["type"]] == name, text)
            check(spellings[instance["signature"]] == f"[]{name}({name})", "wrong concrete signature")
            body = {definition[e["begin"]:e["end"]]: e for e in instance["expressions"]}
            check(body["7"].get("constantBits") == "0x7" and spellings[body["7"]["type"]] == name, "lost literal context")
            check(spellings[body["x"]["type"]] == name, "an instance lost its parameter binding")
    left = write(root, "left_payload.aoo", "module left; export type Payload {}")
    right = write(root, "right_payload.aoo", "module right; export type Payload {}")
    nominal = write(root, "nominal_calls.aoo", "import left:Payload as A; import right:Payload as B; "
                    "T id<type T>(T x) => x; void call(A a, B b) { id(a); id(b); }")
    result = run(executable, "--dump", "types", nominal, left, right)
    check(result.returncode == 0, result.stderr.decode())
    caller = next(f for f in (cast(Dump, json.loads(row)) for row in result.stdout.splitlines()) if f["file"] == str(nominal))
    types = {entry["id"]: entry["spelling"] for entry in caller["types"]}
    check({types[item["arguments"][0]] for item in caller["instances"]} == {"left:Payload", "right:Payload"},
          "same-spelled nominal type arguments must keep their declaration identity")
    bad = write(root, "bad_generic.aoo", "import api:id; u8 bad = id<u8>(300);")
    result = run(executable, lib, api, bad)
    check([(p, c) for p, _, _, _, _, c in diagnostics(result)] == [(str(bad), "type.literal-range")],
          result.stderr.decode())


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    executable = parser.parse_args(namespace=Options()).executable.resolve()
    check_cases(executable)
    check_exact_values(executable)
    check_numeric_corpus(executable)
    with TemporaryDirectory() as temporary:
        root = Path(temporary)
        check_nominal_types(executable, root)
        check_generic_instances(executable, root)
        lib = write(root, "lib.aoo", "module lib; export type Byte = u8; export Byte id(Byte x) => x;")
        provider = write(root, "global.aoo", "module data; export auto n = 255u8;")
        consumer = write(root, "consumer.aoo", "import data:n; auto m = n; u8 read() => m;")
        for order in ((provider, consumer), (consumer, provider)):
            result = run(executable, "--dump", "types", *order)
            check(result.returncode == 0, result.stderr.decode())
            file = next(f for f in (cast(Dump, json.loads(row)) for row in result.stdout.splitlines())
                        if f["file"] == str(consumer))
            types = {entry["id"]: entry["spelling"] for entry in file["types"]}
            check(all(types[e["type"]] == "u8" for e in file["expressions"]), "cross-file auto lost its type")
        for number in (255, 300):
            source = f"import lib:id; u8 use() => id({number});"
            user = write(root, "user.aoo", source)
            for order in ((user, lib), (lib, user)):
                result = run(executable, "--dump", "types", *order)
                errors = diagnostics(result)
                expected = [] if number == 255 else [(str(user), source.index("300") + 1, "type.literal-range")]
                check([(p, c, code) for p, _, c, _, _, code in errors] == expected, result.stderr.decode())
                files = [cast(Dump, json.loads(row)) for row in result.stdout.splitlines()]
                file = next(f for f in files if f["file"] == str(user))
                if number == 255:
                    types = {entry["id"]: entry["spelling"] for entry in file["types"]}
                    typed = {source[e["begin"]:e["end"]]: types[e["type"]] for e in file["expressions"]}
                    check(typed["255"] == typed["id(255)"] == "u8", "alias or expected type lost")
    print("Type checker and dump probes passed.")


if __name__ == "__main__":
    main()