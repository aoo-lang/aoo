"""Check the program type table, function signatures and contextual expression types."""

import argparse
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import NotRequired, TypedDict, cast

from instantiation_cases import COUNT, COUNTER, DEPTH, INFINITE, PAIR, evaluations, limited_cases, stress_cases
from stage_schema import records
from test_frontend import check, diagnostic_messages, diagnostics, run
from test_modules import write


class Options(argparse.Namespace):
    executable: Path


class Target(TypedDict):
    fileID: int
    index: int
    declarator: int


class Conversion(TypedDict):
    kind: str
    target: int


class Pattern(TypedDict):
    pattern: int
    arm: int
    variant: NotRequired[Target]
    binding: NotRequired[dict[str, int]]


class Statement(TypedDict):
    index: int
    type: int
    target: NotRequired[dict[str, str | int]]


class Expression(TypedDict):
    begin: int
    end: int
    type: int
    constantBits: NotRequired[str]
    compileTimeBranch: NotRequired[bool]
    builtin: NotRequired[str]
    stringSliceLength: NotRequired[int]
    category: NotRequired[str]
    receiver: NotRequired[str]
    target: NotRequired[Target]
    conversions: NotRequired[list[Conversion]]
    patterns: NotRequired[list[Pattern]]
    failures: NotRequired[list[Target]]
    instance: NotRequired[int]


class Discriminant(TypedDict):
    variant: Target
    value: str


class TypeEntry(TypedDict):
    tagType: NotRequired[int]
    discriminants: NotRequired[list[Discriminant]]
    id: int
    spelling: str


class ArgumentPack(TypedDict):
    slot: int
    start: int
    length: int


class ExpansionStep(TypedDict):
    site: int
    element: int


class Expansion(TypedDict):
    path: list[ExpansionStep]
    expressions: list[Expression]


class Instance(TypedDict):
    id: int
    arguments: list[int]
    signature: int
    expressions: list[Expression]
    argumentPacks: NotRequired[list[ArgumentPack]]
    runtimePacks: NotRequired[list[ArgumentPack]]
    expansions: NotRequired[list[Expansion]]


class Dump(TypedDict):
    file: str
    expressions: list[Expression]
    types: list[TypeEntry]
    instances: list[Instance]
    statements: list[Statement]


def check_builtin_primitives(executable: Path) -> None:
    primitives = (
        "u8", "u16", "u32", "u64", "usize", "i8", "i16", "i32", "i64", "isize",
        "f32", "f64", "bool", "void", "^",
    )
    for source in ("module app;", "i32 identity(i32 value) => value;"):
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
        dump, = (cast(Dump, row) for row in records("types", result.stdout))
        spellings = [entry["spelling"] for entry in dump["types"]]
        for name in primitives:
            check(spellings.count(name) == 1, f"{source}: {name} must be interned exactly once: {spellings}")


def check_comptime_value_spelling(executable: Path) -> None:
    source = '''type P [public u8 x; public u8 y;]
type R { public u8 x; public u8 y; }
type Maybe<type T> [public T extra; public u8 x;]
enum E { A, B(u8) }
type Box<type... Ts> {}
type Left<type... Ts, u8 N> {}
type Between<u8 N, type... Ts, bool B> {}
type Right<u8 N, type... Ts> {}
trait Before<type... Ts, u8 N> {}
trait Middle<u8 N, type... Ts, bool B> {}
trait After<u8 N, type... Ts> {}
type Holds { trait Before<1> {} trait Middle<1, true> {} trait After<1> {} }
u8 values<P X, R Y, E Z, u8..u8 W>() => X.x;
u8 more<Maybe<void> X, u8[0] Empty, u8[2][2] Nested, E Z, u8..=u8 W>() => X.x;
bool floats<f32 F>() => F.toBits() == 0x80000000;
u32 packed<i8 V, f32 F, type... Ts>() => F.toBits();
R[2] data = [{x = 1, y = 2}; 2];
u8! g = 3;
i32 answer<type T>() => 42;
void refs<u8* A, u8!* B, []i32() F, []i32(i32) L, u8*? Null, []i32()? Empty>() {}
void probe() {
    Box<> b {};
    Left<1> left {};
    Between<1, true> between {};
    Right<1> right {};
    values<P [1; 2], R {x = 1, y = 1}, E:B(2), 1u8..3u8>();
    more<Maybe<void> {x = 3}, u8[0] [], u8[2][2] [[9; 2]; 2], E:A, 2u8..=2u8>();
    refs<(&data[1].y), (&g!), answer<u8>, ([] i32 (i32 n) => n), void, void>();
    floats<-0.0f32>();
    packed<-(128i8), f32:fromBits(0x7f800001)>();
    packed<-0x80i8, f32:fromBits(0x7fc00001)>();
    packed<-128i8, f32:fromBits(0x7f800001)>();
    packed<-128i8, -f32:nan>();
    packed<-128i8, f32:inf>();
}
'''
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0, result.stderr.decode())
    dump, = (cast(Dump, row) for row in records("types", result.stdout))
    spellings = {entry["id"]: entry["spelling"] for entry in dump["types"]}
    expected = {"P [1; 2]", "R {x = 1, y = 1}", "E:B(2)", "1u8..3u8", "Box<>", "Before<1u8>",
                "Middle<1u8, true>", "After<1u8>", "-0.0f32", "-128i8", "f32:fromBits(0x7f800001)",
                "f32:fromBits(0x7fc00001)", "-f32:nan", "f32:inf", "Maybe<void> {x = 3}", "u8[0] []",
                "u8[2][2] [u8[2] [9; 2]; 2]", "E:A", "2u8..=2u8", "&data[1].y", "&g!", "answer<u8>",
                "[] i32 (i32 n) {...}", "Left<1u8>", "Between<1u8, true>", "Right<1u8>"}
    check(expected <= set(spellings.values()), repr(expected - set(spellings.values())))
    specializations = [item for item in dump["instances"] if item["arguments"] and spellings[item["arguments"][0]] == "-128i8"]
    check(len(specializations) == 4, f"Bit-pattern identity changed: {specializations!r}")

    closures = "i32 answer() => 42; i32 copy<[]i32() A, []i32() B>() => A(); []i32() f0 = answer;"
    for i in range(1, 13):
        closures += f"[]i32() f{i} = copy<f{i - 1}, f{i - 1}>;"
    closures += "void record<[]i32() F>() {} void use() { record<f12>(); }"
    result = run(executable, "--emit", "types", "--literal-code", closures)
    check(result.returncode == 0, result.stderr.decode())
    bounded, = (cast(Dump, row) for row in records("types", result.stdout))
    check(any(entry["spelling"] == "..." for entry in bounded["types"]), "Nested function spellings exceeded the display budget")

    calls = ('collect<"A">();', "collect<u8[1] [65]>();")
    for order in (calls, calls[::-1]):
        code = "void collect<u8[auto]... Text>() {} void use() { " + " ".join(order) + " }"
        result = run(executable, "--emit", "types", "--literal-code", code)
        check(result.returncode == 0, result.stderr.decode())
        shared, = (cast(Dump, row) for row in records("types", result.stdout))
        check(len(shared["instances"]) == 1, f"Different sources split the shared specialization: {order!r}")

    bad_literals = {"128i8": "type.literal-range", "-129i8": "type.literal-range", "0i8 - 128i8": "type.literal-range",
                    "-(-128i8)": "type.integer-operation"}
    for expr, code in bad_literals.items():
        result = run(executable, "--emit", "types", "--literal-code", f"i8 invalid = {expr};")
        check([item[-1] for item in diagnostics(result)] == [code], result.stderr.decode())

    for argument, display in ((r'f"Hello, World!\n"', r'"Hello, World!\n"'),
                              (r'f"Hello, World!\x0a"', r'"Hello, World!\x0a"')):
        text = f"void broken<u8[auto]... Text>() {{ Text[0][99]; }} void call() {{ broken({argument}); }}"
        result = run(executable, "--emit", "types", "--literal-code", text)
        check(any(f"In `broken<{display}>`." in message for _, message in diagnostic_messages(result)), result.stderr.decode())

    for params, args, display in (("type... Left, u8 A, type... Middle, bool B, type... Right", "A := 1, B := true", "1u8, true"),
                                  ("type... Ts", "", "")):
        text = f"void broken<{params}>() {{ u8[1] items = [0]; items[99]; }} void call() {{ broken<{args}>(); }}"
        result = run(executable, "--emit", "types", "--literal-code", text)
        check(any(f"In `broken<{display}>`." in message for _, message in diagnostic_messages(result)), result.stderr.decode())


def check_parameter_packs(executable: Path) -> None:
    source = ("usize sum<type... Ts>(Ts... values) { usize! total = 0; "
              "for auto value in values { total += value as usize; } return total; } "
              "usize use() => sum(1u8, 2u16) + sum(); "
              "usize mono(u32 head, bool... flags) => flags:len; "
              "usize useMono() => mono(1u32) + mono(2u32, true, false);")
    result = run(executable, "--no-std", "--emit", "types", "--literal-code", source)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    dump, = (cast(Dump, row) for row in records("types", result.stdout))
    spellings = {entry["id"]: entry["spelling"] for entry in dump["types"]}
    instances = {tuple(spellings[arg] for arg in item["arguments"]): item for item in dump["instances"] if "argumentPacks" in item}
    check(set(instances) == {(), ("u8", "u16")}, repr(instances))
    empty, populated = instances[()], instances[("u8", "u16")]
    check(empty["argumentPacks"] == [{"slot": 0, "start": 0, "length": 0}] and not empty.get("expansions"), repr(empty))
    check(populated["argumentPacks"] == [{"slot": 0, "start": 0, "length": 2}], repr(populated))
    expansions = populated.get("expansions", [])
    check(len(expansions) == 2 and all(len(item["path"]) == 1 for item in expansions), repr(expansions))
    check([item["path"][0]["element"] for item in expansions] == [0, 1], repr(expansions))
    at = source.index("value as usize")
    for expansion, element in zip(expansions, ("u8", "u16"), strict=True):
        check(any(expr["begin"] == at and expr["end"] == at + len("value") and spellings[expr["type"]] == element
                  for expr in expansion["expressions"]), repr(expansion))
    mono_packs = [item.get("runtimePacks", []) for item in dump["instances"] if "argumentPacks" not in item]
    check(len(mono_packs) == 2 and all(len(pack) == 1 for pack in mono_packs), repr(mono_packs))
    check({(pack[0]["slot"], pack[0]["start"], pack[0]["length"]) for pack in mono_packs} == {(1, 1, 0), (1, 1, 2)}, repr(mono_packs))

    for source, expected in (
        ("type Byte = u8; void f(Byte... a, u8... b) {}", ["type.pack-adjacent"]),
        ("void f(u8*... a, u8*... b) {}", ["type.pack-adjacent"]),
        ("type Pair<type T> = T[2]; void f(Pair<u8>... a, u8[2]... b) {}", ["type.pack-adjacent"]),
        ("void f<type T>(T*... a, T*... b) {}", ["type.pack-adjacent"]),
        ("void f<type T>(T[]... a, T[]... b) {}", ["type.pack-adjacent"]),
        ("void f<type T, usize N>(T[N]... a, T[N]... b) {}", ["type.pack-adjacent"]),
        ("void f<type T, type U, U N>(T[N]... a, T[N]... b) {}", ["type.pack-adjacent"]),
        ("void f(u8*... a, u8!*... b) {}", []),
        ("void f(u8[2]... a, u8[3]... b) {}", []),
        ("type Byte = u8; type Word = u16; void f(Byte... a, Word... b) {}", []),
        ("type Pair<type T> = T[2]; void f(Pair<u8>... a, Pair<u16>... b) {}", []),
        ("void f<type T>(T*... a, T!*... b) {}", []),
        ("void f<type T, type U>(T*... a, U*... b) {}", []),
        ("void f<type T, usize N, usize M>(T[N]... a, T[M]... b) {}", []),
    ):
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", source)
        check(result.returncode == int(bool(expected)) and [row[-1] for row in diagnostics(result)] == expected,
              f"{source}: {result.stderr.decode()}")


def check_pack_calls(executable: Path) -> None:
    shared = "type Sep {}\nvoid pair<type... Ts>(Ts... xs, Sep sep, Ts... ys) {}\n"
    runtime = (
        ("void take(u8... xs) {}", "take(xs := true);", "true", "type.mismatch"),
        ("void take(u8... xs, bool end) {}", "take(1u8, end := 2u8);", "2u8", "type.mismatch"),
        ("void take<type... Ts>(Ts... xs) {}", "take<u8>(xs := true);", "true", "type.mismatch"),
        (shared, "pair(2u8, Sep {}, 1u16);", "1u16", "type.deduction-conflict"),
        (shared, "pair(2u8, Sep {}, 1u16, 3u8);", "3u8", "type.pack-length"),
        ("void take(u8... xs) {}", "take(xs := auto);", "xs := auto", "type.argument-default"),
        ("void take<type... Ts>(Ts... xs) {}", "take(xs := auto);", "xs := auto", "type.argument-default"),
        ("void take<type... Ts>(Ts... xs) {}", "take<u8>(xs := auto);", "xs := auto", "type.argument-default"),
        ("void take(u8... xs) {}", "take(auto);", "auto", "type.argument-default"),
        ("void take(u8... xs := 1; 2) {}", "take(1u8, auto);", "auto", "type.argument-distribution"),
        ("void take(u8... xs := 1; 2) {}", "take(auto, 1u8);", "1u8", "type.argument-distribution"),
    )
    other = (
        (shared, "pair(1, Sep {}, 2);", "1,", "type.deduction-missing"),
        ("void take(u8[1]... a, u8[2]... b) {}", "take([1, 2, 3]);", "[1", "type.argument-distribution"),
        ("type A { public u8 a; } type B { public u16 a; } void take(A... a, B... b) {}",
         "take({a = 1});", "{a", "type.argument-ambiguity"),
        ("usize sized<u8... X, u16... Y>() if X:len == 1 => Y:len;",
         "sized<1>();", "1>", "type.argument-ambiguity"),
        ("usize text<u8[auto]... X, u16[auto]... Y>() => X:len + Y:len;",
         'text(f"x");', 'x"', "type.argument-ambiguity"),
        ("trait T {} usize kinds<type... X, trait... Y>() => X:len + Y:len;",
         "kinds<T, u8>();", "u8", "type.argument-distribution"),
    )
    for cases, stages in ((runtime, ("types", "mir", "ir")), (other, ("types",))):
        for declarations, call, at, code in cases:
            source = f"{declarations.rstrip()}\ni32 main() {{\n    {call}\n    return 0;\n}}"
            line = source.splitlines()[-3]
            want = [(len(source.splitlines()) - 2, line.index(at) + 1, code)]
            for stage in stages:
                process = run(executable, "--emit", stage, "--literal-code", source)
                actual = [(row[1], row[2], row[-1]) for row in diagnostics(process)]
                check(actual == want and (stage != "ir" or not process.stdout),
                      f"{call} ({stage}): expected {want}, got {process.stderr.decode()}")

    for declarations, pattern, code, stage in (
        ("void take<type... Ts>(u8 tag, Ts!... xs) {}\n"
         "void forward<type... Ts>(Ts!... ys) { take(1u8, ...ys); }",
         "...ys", "own.view-marker", "types"),
        ("void take(u8... xs) {}\nvoid forward(u8!... ys) { take(...ys!); }",
         "...ys!", "own.view-marker", "types"),
        ("type Move { dup = void; } void take(u8 tag, ~Move... xs) {}\n"
         "void forward(Move... ys) { take(1u8, ...ys); }",
         "...ys", "own.missing-void-marker", "types"),
        ("type Move { dup = void; } void take<type... Ts>(~Ts... xs) {}\n"
         "void forward<type... Ts>(Ts... ys) { take(...ys); }\n"
         "void use() { forward(Move {}); }",
         "...ys", "own.missing-void-marker", "mir"),
        ("void take(~u8... xs) {}\n"
         "void forward(~u8... ys) { take(...(~ys)); take(~ys[0]); }\n"
         "void use() { forward(1u8); }",
         "~ys[0]", "own.use-void", "mir"),
    ):
        process = run(executable, "--emit", stage, "--literal-code", declarations)
        row = declarations.splitlines()[1]
        actual = [(error[1], error[2], error[-1]) for error in diagnostics(process)]
        check(actual == [(2, row.index(pattern) + 1, code)], process.stderr.decode())

    source = Path(__file__).with_name("run") / "pack_call_distribution.aoo"
    process = run(executable, "--emit", "types", source)
    check(process.returncode == 0 and not process.stderr, process.stderr.decode())
    dump, = (cast(Dump, row) for row in records("types", process.stdout))
    spelling = {entry["id"]: entry["spelling"] for entry in dump["types"]}
    instances = dump["instances"]
    shared_packs = [instance for instance in instances if len(instance.get("runtimePacks", [])) == 2
                    and "argumentPacks" in instance]
    check(len(shared_packs) == 1, repr(shared_packs))
    shared_instance, = shared_packs
    check(shared_instance.get("runtimePacks") == [{"slot": 0, "start": 0, "length": 1}, {"slot": 2, "start": 2, "length": 1}]
          and [spelling[index] for index in shared_instance["arguments"]] == ["u8"], repr(shared_instance))
    default_instances = [instance for instance in instances
                         if [spelling[index] for index in instance["arguments"]] == ["u8", "bool"]]
    check(len(default_instances) == 1
          and default_instances[0].get("argumentPacks") == [{"slot": 0, "start": 0, "length": 2}], repr(default_instances))

    comptime_packs = {tuple(spelling[index] for index in instance["arguments"]): instance["argumentPacks"]
                      for instance in instances if "argumentPacks" in instance}
    populated = [{"slot": 0, "start": 0, "length": 1}, {"slot": 1, "start": 1, "length": 1}]
    check(comptime_packs.get(("u8", "Marker")) == comptime_packs.get(("2u16", "true")) == populated,
          repr(comptime_packs))
    check(comptime_packs.get(("u8[1] [120]",)) == [{"slot": 0, "start": 0, "length": 1}, {"slot": 1, "start": 1, "length": 0}],
          repr(comptime_packs))


def check_cases(executable: Path) -> None:
    twice = "usize twice(usize n) => n * 2; "
    conditional = twice + "type Cond<type T> if T == u8 { public usize a = twice(2); }"
    cases: list[tuple[str, str | None, str]] = [
        (conditional, "type.default-constant", "twice(2)"),
        (conditional + " Cond<u8> c = {};", "type.default-constant", "twice(2)"),
        ("type Cond<type T> if T == u8 { public usize size = T:type:size; } Cond<u8> c = {};", None, ""),
        (twice + "type Gen<type T> { public usize a = twice(2); }", "type.default-constant", "twice(2)"),
        (twice + "type Plain { public usize a = twice(2); }", "type.default-constant", "twice(2)"),
        ("u8 k<u8 N> = N; u8 a<type A>() => k<1>; u8 b<type B>() => if (true) k else k;"
         " u8 c<type C>() => (k);", "type.constant-arguments", "k);"),
        ("void f(bool flag) { if flag {} else if true {} else { missing(); } }", "type.unknown-name", "missing"),
        ("u8 f(bool flag) => if (flag) 1 else if (true) 2 else absent;", "type.unknown-name", "absent"),
        ("void f() { u8 x = 1; if false { auto p = &x; } if (x == 1) {} else { absent(); } }", None, ""),
        ("void f<type T>(T x) { u8 a=1; if (a==1) {} else { absent(); } if T:type:is_array { auto p=&a; } }"
         " void call() { f(1u8); }", None, ""),
        ("u8*? p = void; void ready() if !p {}", None, ""),
        ("void bad<type T>() if false { Missing:item(); } void f() { bad<u8>(); }",
         "type.declaration-condition", "bad<u8>"),
        ("type X<usize N> if N > 2 { public u8 a; } X<N> make<usize N>() => {a=1}; void f() { make<1>(); }",
         "type.declaration-condition", "make<1>"),
        ("type Box<type T> { public T x; public Box<T> wrap(T v) => {x=v}; public Box<T> copy(self) => self:wrap(self.x); }"
         " u8 f() { Box<u8> a={x=2}; return a.copy().x; }", None, ""),
        ("type T {} bool f() => T:type:is_condition;", "resolve.reflection-item", "is_condition"),
        ("type Empty {} type Values<type T> { T!*? p; public void set(self!, ~T v) { self.p??[1] := v; } } "
         "void f(Values<Empty>! a) { a.set(Empty {}); }", "type.pointer-size", "self.p"),
        ("type Empty {} type Box<type T> { T value; } void f(Box<Empty>!* p) { p[0]; }", "type.pointer-size", "p[0]"),
        ("type Empty {} void f(Empty* p) { p + 1; }", "type.pointer-size", "p + 1"),
        ("enum Zero as void { z(u8[0]) } void f(Zero!* p) { p[1]; }", "type.pointer-size", "p[1]"),
        ("type Entry { public u8 n; } type Read { Entry* p; Entry* op[](self, usize i) => self.p + i; } "
         "void f(Read! a) { a[0].n = 1; }", "type.index", "a[0]"),
        ("type T { bool op if(self, i32 extra) => true; }", "type.condition-receiver", "bool op"),
        ("trait X {} type T { trait X { bool op if(self) => true; } }", "parse.condition-context", "if("),
        ("trait X {} type T {} u8 f(T t) => (X in t)[0];", "type.operator-operand", "(X in"),
        ("enum E { A, B bool op if(self) => true; } bool f(E e) => !e;", None, ""),
        ('import "C":long as WinLong; WinLong f() => 2147483648;', "type.literal-range", "2147483648"),
        ('import "C":char; char f() => -1;', "type.literal-range", "-1"),
        ('import "C":int as Count; i32 f() => (Count);', "type.name-category", "Count)"),
        ('import "C":short; short<u8> f() => 1;', "type.argument-count", "<u8>"),
        ('import "C":short; i32 f() => short<u8>;', "type.argument-count", "<u8>"),
        ("int f() => 1;", "type.unknown-name", "int"),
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
        ("T id<type T>(T x) => x; void probe() { u8 n = id<u8>(300); }", "type.literal-range", "300"),
        ("T id<type T>(T x) => x; void probe() { u16 n = id<u16>(300); u8 m = id<u8>(255); }", None, ""),
        ("T pick<type T>(T x, T y) => x; void probe() { auto a = pick(1, 2u16); auto b = pick(2u16, 1); }", None, ""),
        ("T pick<type T>(T x, T y) => x; void probe() { auto a = pick(1u8, 2u16); }", "type.deduction-conflict", "2u16"),
        ("T pick<type T>(T x, T y) => x; void probe() { auto a = pick<u16>(1u8, 2u16); }", "type.mismatch", "1u8"),
        ("T id<type T>(T x) => x; void probe() { auto n = id(1); }", "type.deduction-missing", "id(1)"),
        ("T id<type T>(T x) => x; void probe() { u8 n = id(1); u64 m = id(1u32); }", None, ""),
        ("T id<type T := u8>(T x) => x; void probe() { auto n = id(300); }", "type.literal-range", "300"),
        ("T id<type T := u8>(T x) => x; void probe() { u16 n = id(300); }", None, ""),
        ("T id<type T>(T x) => x; void probe() { u8 n = id<T := u8>(1); }", None, ""),
        ("T id<type T>(T x) => x; void probe() { auto n = id<3>(1); }", "type.argument-type", "3>"),
        ("T constant<type T>() { type A = T; A x = 300; return x; } void probe() { u16 a = constant(); u8 b = constant(); }", "type.literal-range", "300"),
        ("T id<type T>(T x) => x; void probe() { u32 ch = id('A'); auto bytes = id(\"abc\"); }", None, ""),
        ("T f<type T>(T x) => f(x); void probe() { u8 n = f(1); }", None, ""),
        ("T id<type T>(T x) => x; T other<type T>(T x) => id<T>(x); void probe() { u16 n = other(1); }", None, ""),
        ("T make<type T>() => 1; T id<type T>(T x) => x; void probe() { u8 n = id(make()); }", None, ""),
        ("T id<type T>(T x) => x; void probe() { auto n = id(id(1u8)); }", None, ""),
        ('T id<type T>(T x) => x; void probe() { auto s = id(id("abc")); }', None, ""),
        ("T make<type T := u16>() => 1; T id<type T>(T x) => x; void probe() { auto n = id(make()); }", None, ""),
        ("T make<type T := u8>() => 300; void probe() { u16 n = make<auto>(); }", "type.literal-range", "300"),
        ("U make<type T := u16, type U := T>() => 300; void probe() { auto n = make(); }", None, ""),
        ("T* first<type T>(T[] xs) => xs.ptr(); u8!* head(u8![] xs) => first(xs);", None, ""),
        ("T* first<type T>(T[] xs) => xs.ptr(); u8* head(u8[2] xs) => first(xs);", "type.mismatch", "xs);"),
        ("T*? find<type T>(T*? p) => p; void f(u8* p) { find(p); }", "type.mismatch", "p);"),
        ("T!* make<type T>() { for {} } type Node {} void probe() { Node*? n = make(); }", None, ""),
        ("T[2] f<type T>(T[2] x) => x; u16[2] g(u16[2] x) => f(x);", None, ""),
        ("U apply<type T, type U>(T x, []U(T) f) => f(x); void probe() { auto n = apply(1u8, [] u16 (u8 v) => v); }", None, ""),
        ("T id<type T>(T x) => dup x; enum E { A, B(u8) } void probe() { E e = id(B(255)); }", None, ""),
        ("T id<type T>(T x) => x; void probe() { u8[2] xs = id([1, 300]); }", "type.literal-range", "300"),
        ("T shift<type T>(T x) => x << 8; void probe() { auto a = shift(1u16); auto b = shift(1u8); }", "type.literal-shift", "8;"),
        ("T id<type T>(T x) => x; T wrap<type T := u8>(T x) => x; void probe() { auto a = wrap(id(1)); }", None, ""),
        ("T id<type T>(T x) => x; u8[2] f() => id<u8[2]>([1, 2]);", None, ""),
        ("T id<type T>(T x) => x; u8[2] f() => id<u8[2]>([1, 300]);", "type.literal-range", "300"),
        ("T id<type T>(T x) => x; u8!* f(u8!* x) => id<u8!*>(x);", None, ""),
        ("void f<type T>() {} void g() { f<u16(u8)>(); f<u16..u16>(); }", None, ""),
        ("void f<type T>() { f<T*>(); } void g() { f<u8>(); }", "type.instantiation-depth", "f<T*>"),
        ("T f<type T>(T x) => g<T>(x); T g<type T>(T x) => f<T>(x); void probe() { u16 n = f(300); }", None, ""),
        ("u16 f(u8 v) => v;", None, ""),
        ("u8 f(u8 v) => g(v); u8 g(u8 v) => f(v);", None, ""),
        ("u8 f(u8 v) => v; u16 g() => f(300) + 1;", "type.literal-range", "300"),
        ("u16 f(u16 v) => v + 1;", None, ""),
        ("type S { public u8 n; } bool f(S x) => x.n;", "type.mismatch", "x.n"),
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
        ("void f(u8 x := 1) {} void g() { f(); }", None, ""),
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
        ("type L {} void close(~L x) => ~x;", None, ""),
        ("type L {} L bad(~L x) { return ~x; }", "type.mismatch", "~x;"),
        ("type L {} L bad(~L x) => ~x;", "type.mismatch", "~x;"),
        ("type L {} void f(~L x) { L other = ~x; }", "type.mismatch", "~x;"),
        ("type L {} void read(L x) {} void f(~L x) { read(~x); }", "type.mismatch", "~x);"),
        ("type L {} void take(~L x) {} void f(~L x) { take(~x); }", None, ""),
        ("type L { public u8 n; } void take(L x) ~x.n {} void f(~L x) { take(~x); }", None, ""),
        ("type L {} T take<type T>(~T x) => x; L f(~L x) => take(~x);", None, ""),
        ("enum E { Item(u16) } E f(~u16 x) => E:Item(~x);", None, ""),
        ("void f(~u8 a) { auto x = a; ~x; }", None, ""),
        ("void take(~u8 n) {} void f(u8* p) { take(~p[0]); }", "type.void-place", "~p[0]"),
        ("void f(u8[] a, usize..usize r) { ~a[r]; }", "type.void-place", "~a[r]"),
        ("void f(u8!* p) { ~*p; }", None, ""),
        ("void f() { ~true; }", "type.void-place", "~true"),
        ("u16[] f(u16[4] a, usize..usize r) => a[r];", None, ""),
        ("u16[] f(u16[] a, u8..=u8 r) => a[(r)];", None, ""),
        ("u16![] f(u16!* p, isize..isize r) => p[r];", None, ""),
        ("u16[] f(u16[] a, i8..i8 r) => a[r];", "type.slice-bounds", "r];"),
        ("u16 f(u16[] a, usize i) => a[i];", None, ""),
        ("u16 f(u16[] a, usize..usize r) => a[r];", "type.mismatch", "a[r]"),
        ('u8[] banner = "AOO"; void wide(u16[] text) {} void f() { wide("hello"); }', None, ""),
        ('u32[] f() => "hello";', None, ""),
        ('void f(u8[] text := ("hi")) {}', "type.default-address", '"hi"'),
        ('type V { public u8[] s; } void f(V v := V {s = "hi"}) {}', "type.default-address", '"hi"'),
        ('enum E { S(u8[]) } void f(E e := E:S("hi")) {}', "type.default-address", '"hi"'),
        ('u8![] f() => "hi";', "type.literal-mutability", '"hi"'),
        ('i16[] f() => "hi";', "type.literal-encoding", '"hi"'),
        ('u16[] f() => "\\x41";', "type.literal-encoding", '"'),
        ('u8[] f() => c"hi";', "type.mismatch", 'c"'),
        ('u8[] f(u8[2] a) => a;', "type.mismatch", "a;"),
        ('void first<type T>(T[] a) {} void f() { first("abc"); }', "type.mismatch", '"abc"'),
        ('void first<type T>(T[] a) {} void f() { first<u16>("abc"); }', None, ""),
        ('void pair<type T>(T[] text, T n) {} void f() { pair("abc", 1u16); }', None, ""),
        ("type Exit = i32; Exit main() => 0;", None, ""),
        ("type Exit = u8; Exit main() => 0;", "type.entry-result", "Exit main"),
        ("enum E { A } void f(E e) { match e { 0 {} }; }", "type.variant-pattern", "0 {}"),
        ("u8 f<type T>(T x) => match x { else => 1; };", "parse.match-only-else", "else"),
        ("void f(u8*? p) { u8* v = p else match { 0 {} }; }", "type.unwrap-match", "0 {}"),
        ("enum E { Ok(u8), else: Bad } void f(E e) { u8 v = e else { break true; }; }", "type.mismatch", "true"),
        ("enum E { Ok, else: Bad } u8 f(E e) => if (true) { e else { break 1; }; break 2; } else 0;",
         "type.unwrap-block-value", "break 1"),
        ("void f(u8*! p, i8! n, u8 k) { p += 1; p -= n; n <<= k; }", None, ""),
        ("void f(bool x, bool y) { x += y; }", "type.binary-operator", "x +="),
        ("void f(u8 x, u16 y) { x += y; }", "type.mismatch", "x +="),
        ("void f(u8 n) { n[0]; }", "type.index", "n[0]"),
        ("void f() { +true; }", "type.unary-operator", "+true"),
        ("void f(u8 n) { for auto x in n {} }", "type.iterable", "n {}"),
        ("u8 f() { for (; true; ) {} }", None, ""),
        ("u8 f() { for { if (false) break; } }", None, ""),
        ("type P {} enum E { A(P) } bool f(E a, E b) => a == b;", "type.comparison", "a =="),
        ("enum E { A(u8), B } bool f(E a, E b) => a == b;", None, ""),
        ("u8*? f(u8!* p) => p;", None, ""),
        ("u8!* f(u8* p) => p;", "type.mismatch", "p;"),
        ("u8*? f() => void;", None, ""),
        ("enum E { A, B(u8) } E f() => B(255); E g() => E:A;", None, ""),
        ("enum E { A, B(u8) } E f() => B(300);", "type.literal-range", "300"),
        ("enum E { A } E f(u8 A) => A;", "type.ambiguous-variant", "A;"),
        ("type T { public u8 n; } T f() => T { n = 300 };", "type.literal-range", "300"),
        ("u8 read<u8 N>() => N; u8 f(u8 x) => read<x>();", "type.comptime-value", "x>()"),
        ("type Buf<u8 N> {} void f(u8 x) { Buf<x> b {}; }", "type.comptime-value", "x> b"),
        ("type Ptr<u8* P> {} u8[2] data = [1, 2]; void f(usize i) { Ptr<&data[i]> p {}; }",
         "type.comptime-value", "&data[i]"),
        ("type Ptr<u8* P> {} u8 data = 3; u8* p = &data; void f() { Ptr<p> x {}; }",
         "type.comptime-value", "p> x"),
        ("type Key<u8 N> {} void f() { u8 n = 2; Key<n> k {}; u8* p = &n; }",
         "type.comptime-value", "n> k"),
        ("type Pair { public u8 x; } type Key<Pair P> {} void f(u8 n) { Key<Pair {x = n}> k {}; }",
         "type.comptime-value", "Pair {x"),
        ("type Ptr<u8* P> {} type R { public u8 n; } R obj {n = 2}; R* p = &obj; void f() { Ptr<&p->n> k {}; }",
         "type.comptime-value", "&p->n"),
        ("type Key<Box<u8> P> {} type Box<type T> { public T v; } void f(u8 n) { Key<Box<u8> {v = n}> k {}; }",
         "type.comptime-value", "Box<u8> {v"),
        ("void f<usize N>(u8[N + 1] a) {}", None, ""),
        ("void f<usize N>(u8[N + 1] x) {} void g(u8[4] x) { f(x); }",
         "type.deduction-missing", "f(x)"),
        ("void f<usize N>(u8[N + 1] x) {} void g(u8[4] x) { f<2>(x); }",
         "type.mismatch", "x);"),
        ("void f<usize N>(u8[N + 1] x, u8[N] y) {} void g(u8[2] x, u8[2] y) { f(x, y); }",
         "type.mismatch", "x, y);"),
        ("u8[N + 1] f<usize N>() => [0; N + 1]; void g() { u8[2] x = f(); }",
         "type.deduction-missing", "f();"),
        ("u8[N + 1] f<usize N>() => [0; N + 1]; void g() { u8[2] x = f<2>(); }",
         "type.mismatch", "f<2>()"),
        ("void f<u8 N>(u8[N + 1] x) {} void g(u8[1] x) { f<255>(x); }",
         "type.integer-operation", "N + 1"),
        ("void f<usize N>(u8[N == 1] x) {} void g(u8[1] x) { f<1>(x); }",
         "type.array-length", "N == 1"),
        ("usize read(usize v) => v; void f<usize N>(u8[read(N)] x) {} void g(u8[1] x) { f<1>(x); }",
         "type.array-length", "read(N)"),
        ("type B<usize M> { public u8[M * 2] bytes; } void g() { B<2> b {bytes = [3, 4, 5]}; }",
         "type.initializer-count", "]};"),
        ("usize width<usize N>(u8[width<N + 1>([1])] a) => N; void g(u8[1] a) { width<1>(a); }",
         "type.array-length", "width<N + 1>"),
        ("u8 f() => 1; u8 unused = f();", "type.global-initializer", "f();"),
        ("bool f() => true; bool unused = false && f();", "type.global-initializer", "false"),
        ("u8 a = 1; u8 b = 2; bool same = &a == &b;", "type.global-initializer", "&a"),
        ("u8 x = 1; usize location = &x as usize;", "type.global-initializer", "&x"),
        ("u8 x = 1; u8* next = &x + 1;", "type.global-initializer", "&x"),
        ("bool valid<u8[auto]... Pieces, type... Ts> = Pieces:len == 0 || Pieces:len == Ts:len + 1; "
         "void log<u8[auto]... Pieces, type... Ts>(Ts... args) if valid<...Pieces, ...Ts> {} "
         'void use() { log(); log("plain"); log(f"text"); log(f"a{1u32}b"); }', None, ""),
        ("usize count<type... Ts> = Ts:len; void check() if count<> == 0 {}", None, ""),
        ("usize count<type... Ts := u8; u16> = Ts:len; void check() if count<> == 2 {}", None, ""),
        ("usize count<type... Ts> = Ts:len; usize x = count;", "type.constant-arguments", "count;"),
        ("usize count<type... Ts, usize N> = Ts:len + N; usize x = count<u32>;",
         "type.constant-arguments", "count<u32>"),
        ("u8 k<u8 N> = N; u8 f() => k;", "type.constant-arguments", "k;"),
        ("u8 k<u8 N, u8 M> = N + M; u8 f() => k<1>;", "type.constant-arguments", "k<1>"),
        ("u8 k<u8 N> = k<N>; u8 f() => k<2>;", "type.constant-cycle", "k<2>"),
        ("u8 f() => 1; u8 k<u8 N> = f(); u8 value = k<1>;", "type.constant-initializer", "f();"),
        ("u8 f(u8 v) => v; u8 k<u8 N> = if (true) f(N) else 0;", "type.constant-initializer", "if (true)"),
        ("u8 x = 1; u8* alias<type T> = &x;", "type.constant-initializer", "&x"),
        ("void same<type T, usize N>(T[N] a, T[N] b) {} void f(u8[2] a, u8[3] b) { same(a, b); }",
         "type.deduction-conflict", "b);"),
        ("void same<usize N>(u8[N] a) {} void f(u8[2] a) { same<3>(a); }", "type.mismatch", "a);"),
        ("u8 f<u8 N>() => N; u8 g() => f<256>();", "type.literal-range", "256"),
        ("type Box<usize N> {} void f() { Box<N := 1, N := 2> b {}; }", "type.duplicate-argument", "N := 2"),
        ("type Box<type T> { Box<T> make(~T x) => {}; } void f() { Box:make(1u8); }", "type.private-field", "make(1u8)"),
    ]
    for source, code, marker in cases:
        result = run(executable, "--emit", "types", "--literal-code", source)
        actual = [(c, d) for _, _, c, _, _, d in diagnostics(result)]
        expected = [] if code is None else [(source.index(marker) + 1, code)]
        check(actual == expected and result.returncode == int(code is not None),
              f"{source}: expected {expected}, got {result.stderr.decode()}")
        check(bool(records("types", result.stdout)), "type analysis produced no file record")


def check_lambda_comptime(executable: Path) -> None:
    body = """{
        type Outer = T;
        usize size = Outer:type:size;
        auto cb = [] usize (T n) {
            T value = id<T>(n);
            type Inner = T;
            auto nested = [] usize () => T:type:size + N;
            if T == u8 { return Inner:type:size + nested(); }
            else { return Outer:type:size + N; }
        };
    }"""
    for definition in (
        "void probe<type T, usize N>() " + body + " void use() { probe<u8, 3>(); probe<u16, 5>(); }",
        "type Box<type T, usize N> { public void probe(self) " + body + " }"
        " void use(Box<u8, 3> a, Box<u16, 5> b) { a.probe(); b.probe(); }",
        "type Box<type T> { public void probe<usize N>(self) " + body + " }"
        " void use(Box<u8> a, Box<u16> b) { a.probe<3>(); b.probe<5>(); }",
    ):
        source = "T id<type T>(T x) => x; " + definition
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(not diagnostics(result), result.stderr.decode())
        file = cast(Dump, records("types", result.stdout)[0])
        types = {entry["id"]: entry["spelling"] for entry in file["types"]}
        instances: list[tuple[str, str | None, str | None, bool | None]] = []
        for instance in file["instances"]:
            expressions = {source[expr["begin"]:expr["end"]]: expr for expr in instance["expressions"]}
            if "id<T>(n)" not in expressions:
                continue
            size = expressions["T:type:size"].get("constantBits")
            check(expressions["Outer:type:size"].get("constantBits") == size, "wrong local alias layout")
            instances.append((types[expressions["id<T>(n)"]["type"]], size, expressions["N"].get("constantBits"),
                              expressions["T == u8"].get("compileTimeBranch")))
        check(sorted(instances) == [("u16", "0x2", "0x5", False), ("u8", "0x1", "0x3", True)], str(instances))

    pick = "[]i32(i32) pick(i32 a := 3) => [] i32 (i32 n) => n; "
    cases: list[tuple[str, str | None, str]] = [
        ("void f() { type A = u8; usize size = A:type:size; }", None, ""),
        ("void f() { auto cb = [] usize () { type A = u8; return A:type:size; }; }", None, ""),
        ("void f<usize N>() { auto cb = [N] usize () => N; } void g() { f<3>(); }", "resolve.shadowing", "N]"),
        ("void f<usize N>() { auto cb = [] usize (usize N) => N; } void g() { f<3>(); }", "resolve.shadowing", "N)"),
        ("void f<type T>() { auto cb = [] void () { usize T = 1; }; } void g() { f<u8>(); }", "resolve.shadowing", "T ="),
        ("void f() { usize n = 1; auto cb = [] usize () => n; }", "type.unknown-name", "n;"),
        ("void f(usize n) { auto cb = [] usize () => n; }", "type.unknown-name", "n;"),
        ("type C { public usize n; public void f(self) { auto cb = [] usize () => self.n; } }", "resolve.receiver", "self.n"),
        ("void f(usize n) { usize x = 1; auto a = [x] usize (usize n) => x + n;"
         " auto b = [] usize () { usize x = 2; return x; }; }", None, ""),
        ("void f() { usize k<usize N> = N; auto cb = [] usize () => k<2>; }", "type.unknown-name", "k<2>"),
        (pick + "i32 f() => pick()(a := 5);", "type.argument-name", "a := 5"),
        (pick + "i32 f() => pick()();", "type.argument-count", "();"),
    ]
    for value in ("zz<2>", "zz<2>()"):
        for context in ("usize n = %s;", "void f() { usize n = %s; }", "void f() { auto cb = [] usize () => %s; }"):
            cases.append((context % value, "type.unknown-name", "zz"))
    for source, code, marker in cases:
        for stage in ("types", "mir"):
            result = run(executable, "--emit", stage, "--literal-code", source)
            actual = [(line, col, diagnostic) for _, line, col, _, _, diagnostic in diagnostics(result)]
            expected = [] if code is None else [(1, source.index(marker) + 1, code)]
            check(actual == expected, f"{stage} {source}: expected {expected}, got {result.stderr.decode()}")


def check_defaults(executable: Path) -> None:
    twice = "usize twice(usize n) => n * 2; "
    constant = "type.default-constant"
    address = "type.default-address"

    def verify(source: str, code: str | None = None, marker: str = "") -> None:
        result = run(executable, "--emit", "types", "--literal-code", source)
        actual = [(line, col, diagnostic) for _, line, col, _, _, diagnostic in diagnostics(result)]
        expected = [] if code is None else [(1, source.index(marker) + 1, code)]
        check(actual == expected, f"{source}: expected {expected}, got {result.stderr.decode()}")

    cases: list[tuple[str, str, str, str | None]] = [
        (twice, "usize", "twice(2) + 1", constant),
        (twice, "usize", "[twice(2), 1][0]", constant),
        (twice, "usize", "if (twice(2) == 4) 1 else 2", constant),
        ("usize! M = 2; ", "usize", "M + 1", constant),
        ("usize g = 2; ", "usize*", "&g", address),
        ("", "u8[]", '"abc"', address),
        ("type R { public usize v; ~self {} } ", "R", "R {v = 1}", constant),
        ("type B { bool op if(self) => true; } B b = {}; ", "usize", "if (b) 1 else 2", constant),
        ("usize g = 2; usize* p = &g; ", "usize", "g + 1", constant),
        ("", "u8", "256", "type.literal-range"),
        (twice, "[]usize(usize)", "twice", None),
        ("", "[]usize(usize)", "[] usize (usize x) => x + 1", None),
        ("usize k<usize N> = N; ", "usize", "k<3>", None),
        ("usize g = 2; ", "usize", "g + 1", None),
        ("", "u8*?", "void", None),
        ("", "u8[3]", '"abc"', None),
        ("type P { public usize v; } ", "P", "P {v = 1}", None),
        ("enum E { V(usize) } ", "E", "E:V(1)", None),
        ("enum E as void { V(usize) } ", "E", "E:V(1)", None),
    ]
    for prefix, target, value, expected in cases:
        for header in ("type C", "type C<type T>", "type C<type T> if T != void"):
            verify(prefix + header + " { public " + target + " a = " + value + "; }", expected, value)
        for header in ("void f", "void f<type T>"):
            verify(prefix + header + "(" + target + " a := " + value + ") {}", expected, value)

    choice = "if (T == u8) 1 else twice(2)"
    for header in ("type C<type T>", "type C<type T> if T != void"):
        record = twice + header + " { public usize a = " + choice + "; } "
        verify(record + "void use(C<u8> a) {}")
        verify(record + "void use(C<u16> a, C<u32> b) {}", constant, choice)
        verify(record + "C<u16> a = {}; C<u32> b = {};", constant, choice)
        verify(header + " { public usize a = T:type:size; } C<u8> a = {}; C<u32> b = {};")
    fn = twice + "void f<type T>(usize n := " + choice + ") {} "
    verify(fn + "void use() { f<u8>(); }")
    verify(fn + "void use() { f<u16>(1); f<u32>(1); }", constant, choice)
    verify(fn + "void use() { f<u16>(); f<u32>(); }", constant, choice)
    verify("void f<type T>(usize n := T:type:size) {} void use() { f<u8>(); f<u32>(); }")
    verify("void f([usize]usize() cb := [usize n = 2] usize () => n) {}", constant, "[usize n")
    verify(twice + "type A { public void f(self, usize a := twice(2) + 1) {} }", constant, "twice(2)")
    verify(twice + "void f() { auto cb = [] usize (usize n := twice(2) + 1) => n; }", constant, "twice(2)")
    verify("usize g = 1; type P { public usize* v; } void f(P p := P {v = &g}) {}", address, "&g")
    verify("usize g = 1; void f(usize n := g) {} usize* p = &g;", constant, "g)")
    exposure = ("usize g = 1; void f(usize n := g) {} "
                "void take<type T>() { if T == u16 { auto p = &g; } } ")
    verify(exposure + "void use() { take<u8>(); f(); }")
    verify(exposure + "void use() { take<u8>(); take<u16>(); f(); }", constant, "g)")
    verify("usize g = 1; void f<type T>(usize n := if (T == u8) g else *(&g)) {} void use() { f<u8>(); }")
    verify("usize g = 1; usize* p = &g; void f([]usize() cb := [] usize () => g) {}")
    verify("usize g = 1; usize v<usize* P> = 2; void f(usize n := v<&g>) {}")
    verify("usize g = 1; void f<usize* P := &g>() {} void call() { f<>(); }")
    verify("type R { public usize v; ~self {} } void f<type T>(T a := R {v = 1}) {}", constant, "R {v")
    verify("type C<type T> { public T a = 1.25; } void use(C<f32> c) {}")
    verify("type P {} void f<type T>(T a := {}) {} void use() { f<P>(); }")
    verify("void f(u8 n := if (true) 1 else 256) {}")
    verify("void f(u8 n := if (false) 1 else 256) {}", "type.literal-range", "256")
    verify(twice + "void f<type T>(T a := twice(2) + 1) {}", constant, "twice(2)")
    verify(twice + "type C<type T> { public T a = twice(2) + 1; }", constant, "twice(2)")
    verify(twice + "type C<type T> { public usize a = twice(2) + T:type:size; }", constant, "twice(2)")
    verify("void f<type T>(u8 n := 256) {} void use() { f<u16>(2); f<u32>(2); }", "type.literal-range", "256")
    verify("enum E { Foo ~self {} } void f(E e := E:Foo) {}", constant, "E:Foo")
    verify("u8 twice(u8 n) => n * 2; void f<type T>(u8 n := if (T == u8) twice(2) else twice(999)) {}"
           " void use() { f<u8>(); }", constant, "if (T")
    verify("type C<type T> { public u8 a = if (T == u8) 1 else 256; } void use(C<u16> a, C<u32> b) {}",
           "type.literal-range", "256")
    verify("void f<type T>(u8 n := if (T == u8) 1 else 256) {} void use() { f<u16>(); f<u32>(); }",
           "type.literal-range", "256")


def check_audited_examples(executable: Path) -> None:
    root = Path(__file__).resolve().parents[1]
    cases: dict[str, list[tuple[str, str | None]]] = {
        "ownership/moving_and_voiding.aoo": [
            ("return ~logger;", "type.mismatch"), ("=> ~logger; // Error", "type.mismatch"),
            ("=> ~logger; // OK", None), ("consume(~b);", None),
        ],
        "expressions/indexing_and_slicing.aoo": [("part = a[window];", None)],
        "expressions/conversions.aoo": [("void!* ptr20", None)],
        "compile-time/comptime_parameters.aoo": [('first("abc");', "type.mismatch")],
        "lexical/string_and_character_literals.aoo": [
            ('takeText("hello");', None), ('takeWide("hello");', None), ('name = "AOO";', None),
            ('buffer = "abc";', "type.literal-mutability"), ('signed = "abc";', "type.literal-encoding"),
            ('view = bytes;', "type.mismatch"),
        ],
        "program/global_variables.aoo": [('motto = "less is more";', None)],
    }
    for fixture, markers in cases.items():
        path = root / "tests" / fixture
        lines = path.read_text(encoding="utf-8").splitlines()
        errors = diagnostics(run(executable, "--emit", "types", path, "--no-std", root / "tools/fixtures/std"))
        for marker, expected in markers:
            locations = [i for i, line in enumerate(lines, 1) if marker in line]
            check(len(locations) == 1, f"{fixture}: expected one source line containing {marker!r}")
            actual = [code for name, line, _, _, _, code in errors if Path(name) == path and line == locations[0]]
            check(actual == ([] if expected is None else [expected]), f"{fixture}:{locations[0]}: {actual}")


def check_lowering_inputs(executable: Path) -> None:
    source = """type Cell { public u8 n; public u8 get(self) => self.n; }
enum E { Some(u8), else: None }
u8*? promote(u8!* p) => p;
u64 read(Cell c) => c.get();
u8 viaPath(Cell c) => Cell:get(c);
u8 fallback(E e) { u8 x = e else 17; return x; }
u8 choose(E e) => match e { Some(n) { break n; } None => 0; };
u8 byte = #arith:wrapping(250u8 + 10);
u8 shifted = #arith:wrapping(1u8 << 9u8);
u64 high = 0x8000000000000000u64 >> 1u8;
u8* advance(u8* base, u16 offset) => base + offset;
enum Wide { First = 255, Next }
u16*~>void arrayIt(u16[4] a) => in a;
u16!*~>void sliceIt(u16![] s) => in s;
u32!*~>void rangeIt() => in (0u32..10);
"""
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(not diagnostics(result), result.stderr.decode())
    file = cast(Dump, records("types", result.stdout)[0])
    spellings = [entry["spelling"] for entry in file["types"]]
    expressions = {source[e["begin"]:e["end"]]: e for e in file["expressions"]}
    wide = next(t for t in file["types"] if t["spelling"] == "Wide")
    check("tagType" in wide and spellings[wide["tagType"]] == "u16"
          and [d["value"] for d in wide.get("discriminants", [])] == ["255", "256"], "wrong inferred enum tag")
    for source_expr, wanted in [("in a", "u16*~>void"), ("in s", "u16!*~>void"), ("in (0u32..10)", "u32!*~>void")]:
        check(spellings[expressions[source_expr]["type"]] == wanted, f"wrong iterator type for {source_expr}")
    place = expressions["self.n"]
    call = expressions["c.get()"]
    check(place.get("category") == "place" and "target" in place, "field storage lost its declaration")
    check(call.get("category") == "prvalue" and call.get("receiver") == "self"
          and call.get("target") == expressions["Cell:get(c)"].get("target") and "target" in call,
          "the two spellings of a method call must select the same declaration")
    check([spellings[x["target"]] for x in call.get("conversions", [])] == ["u64"], "missing return widening")
    check([(x["kind"], spellings[x["target"]]) for x in expressions["p"].get("conversions", [])]
          == [("removeMutability", "u8*"), ("nullable", "u8*?")], "lost a pointer conversion")
    check([spellings[x["target"]] for x in expressions["offset"].get("conversions", [])] == ["usize"],
          "missing pointer offset conversion")
    check(expressions["0x8000000000000000u64 >> 1u8"].get("constantBits") == "0x4000000000000000",
          "unsigned right shift propagated the sign bit")
    match_expr = next(e for text, e in expressions.items() if text.startswith("match e"))
    patterns = match_expr.get("patterns", [])
    check([p["arm"] for p in patterns] == [0, 1] and "binding" in patterns[0]
          and spellings[patterns[0]["binding"]["type"]] == "u8", "missing match binding")
    check("variant" in patterns[1] and expressions["e else 17"].get("failures") == [patterns[1]["variant"]],
          "wrong failure variant")
    check(any(s.get("target", {}).get("index") == file["expressions"].index(match_expr)
              for s in file["statements"]), "missing value break target")
    check(expressions["#arith:wrapping(250u8 + 10)"].get("constantBits") == "0x4"
          and expressions["#arith:wrapping(1u8 << 9u8)"].get("constantBits") == "0x2", "wrong wrapping result")


def check_string_slice_lengths(executable: Path) -> None:
    source = 'u8[] a = "😀"; u16[] b = "😀"; u32[] c = "😀"; u8[] d = ""; auto e = "abc";'
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(not diagnostics(result), result.stderr.decode())
    file = cast(Dump, records("types", result.stdout)[0])
    types = {entry["id"]: entry["spelling"] for entry in file["types"]}
    lengths = [(types[e["type"]], e.get("stringSliceLength")) for e in file["expressions"]]
    check(lengths == [("u8[]", 4), ("u16[]", 2), ("u32[]", 1), ("u8[]", 0), ("u8[3]", None)], str(lengths))


def check_void_types(executable: Path) -> None:
    source = ("void* plain(void!* x) => x; T!* marked<type T>(T!* x) => x; "
              "void* caller(void* p) => marked<void>(p);")
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(not diagnostics(result), result.stderr.decode())
    warnings = [(header[6], header[7]) for header, _ in diagnostic_messages(result)]
    check(warnings == [("warning", "type.redundant-void-mutability")],
          f"expected a single warning for the written void!: {warnings}")
    file = cast(Dump, records("types", result.stdout)[0])
    spellings = {entry["id"]: entry["spelling"] for entry in file["types"]}
    check("void!" not in spellings.values() and "void!*" not in spellings.values(), "void! was interned")
    check(len(file["instances"]) == 1 and spellings[file["instances"][0]["signature"]] == "[]void*(void*)",
          "generic substitution lost the canonical void pointer")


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
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0, result.stderr.decode())
    file = cast(Dump, records("types", result.stdout)[0])
    types = {entry["id"]: entry["spelling"] for entry in file["types"]}
    values = {(e["begin"], e["end"]): (types[e["type"]], e.get("constantBits")) for e in file["expressions"]}
    offset = 0
    for i, (target, expr, bits) in enumerate(cases):
        begin = offset + len(f"{target} n{i} = ")
        check(values[begin, begin + len(expr)] == (target, hex(bits)), f"unexpected folded value for {expr}")
        offset = begin + len(expr) + 2


def check_numeric_corpus(executable: Path) -> None:
    path = Path(__file__).resolve().parents[1] / "tests" / "lexical" / "numeric_literals.aoo"
    result = run(executable, "--emit", "types", path)
    actual = {line for _, line, _, _, _, code in diagnostics(result) if code.startswith(("lex.", "parse.", "type."))}
    expected = {line for line, source in enumerate(path.read_text(encoding="utf-8").splitlines(), 1) if "// Error:" in source}
    check(actual == expected, f"{path.name}: missing {expected - actual}, unexpected {actual - expected}")


def check_c_keyword_types(executable: Path, root: Path) -> None:
    aliases = {
        "char": "u8", "signed_char": "i8", "unsigned_char": "u8",
        "short": "i16", "unsigned_short": "u16", "int": "i32", "unsigned_int": "u32",
        "long": "i32", "unsigned_long": "u32", "long_long": "i64", "unsigned_long_long": "u64",
    }
    api = write(root, "ctypes.aoo", 'module ctypes; export "C":{' + ", ".join(aliases) + "};")
    facade = write(root, "facade.aoo", 'module facade; export ctypes:*; export "C":int;')
    source = ("import module facade; import ctypes:int as CInt; "
              "enum Tag as facade:unsigned_int { Item } enum Tag as u32 {} "
              "bool same() => CInt == facade:long; ")
    for alias in aliases:
        source += f"facade:{alias} read_{alias}(facade:{alias} arg_{alias}) => arg_{alias}; "
    caller = write(root, "caller.aoo", source)
    for order in ((caller, facade, api), (api, facade, caller)):
        result = run(executable, "--emit", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        caller_dump = next(file for file in (cast(Dump, line) for line in records("types", result.stdout))
                           if file["file"] == str(caller))
        types = {entry["id"]: entry["spelling"] for entry in caller_dump["types"]}
        values = {source[e["begin"]:e["end"]]: e for e in caller_dump["expressions"]}
        for alias, primitive in aliases.items():
            check(types[values[f"arg_{alias}"]["type"]] == primitive, f"wrong translation of C {alias}")
        check(values["CInt == facade:long"].get("constantBits") == "0x1", "C aliases lost their type identity")


def check_c_arguments(executable: Path) -> None:
    header = Path(__file__).resolve().parent / "fixtures" / "c-interop.h"
    cases: list[tuple[str, str | None]] = [
        ('strtol(c"12x", (&end!), 10)', None),
        ('strtol(c"12x", (&end), 10)', "type.c-pointee"),
        ('memcpy(&end! as void*, &end as void*, 1)', None),
        ('fill(c"text", 4)', "type.c-pointee"),
        ('strtol(text := c"12", end := void, base := 10)', "type.c-argument"),
        ('strlen(c"text")', None),
    ]
    for expression, expected in cases:
        source = 'import "C":{strtol, memcpy, fill, strlen}; void f() { u8*?! end = void; ' + expression + '; }'
        result = run(executable, "--emit", "types", header, "--literal-code", source)
        check([d[-1] for d in diagnostics(result)] == ([expected] if expected else []), f"{expression}: {result.stderr.decode()}")
        if expected:
            check(str(header) in result.stderr.decode(), result.stderr.decode())


def check_traits(executable: Path, root: Path) -> None:
    library = write(root, "read.aoo", "module reading; export trait Read { i32 read(self); } "
                    "export trait Reader = Read; export type Item { trait Read { i32 read(self) => 42; } }")
    source = ("import module reading; import reading:Item; i32 use(Item x) { "
              "{ trait Local = reading:Read; i32 y = x.read(); } return x.read(); }")
    caller = write(root, "use.aoo", source)
    result = run(executable, "--emit", "types", caller, library)
    check([(col, code) for _, _, col, _, _, code in diagnostics(result)]
          == [(source.rindex("read()") + 1, "type.unknown-member")], result.stderr.decode())
    caller = write(root, "reader.aoo", "import reading:{Item, Reader}; i32 use(Item x) => x.read();")
    for inputs in [(caller, library), (library, caller)]:
        result = run(executable, "--emit", "mir", *inputs)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    library = write(root, "convert.aoo", "module convert; export trait Into<type T> { T get(self); } "
                    "export trait Integer = Into<i32>; export type Box { "
                    "trait Into<i32> { i32 get(self) => 42; } trait Into<u8> { u8 get(self) => 1; } }")
    caller = write(root, "integer.aoo", "import convert:{Integer, Box}; i32 get(Box b) => b.get();")
    for inputs in [(caller, library), (library, caller)]:
        result = run(executable, "--emit", "mir", *inputs)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    cases = [
        ("trait Loop<type T> = Loop<T>; bool f() => Loop<i32> in i32;", "type.declaration-cycle"),
        ("trait Small = u8; void g<Small T>(T x) {} void f() { g(5u16); }", "type.constraint"),
        ("trait M {} enum E for M { Bad(u8) }", "type.trait-payload"),
        ("trait M { i32 f(self); } type T { trait M { u16 f(self) => 1; } }", "type.trait-signature"),
        ("trait M { i32 f(self); } type T { trait M { i32 f(self!) => 1; } }", "type.trait-signature"),
        ("trait M { void f(self); void f(self); }", "type.duplicate-member"),
        ("trait M {} type T {} i32 read<M U>(U obj) => 1; i32 f(T x) => read(x);", "type.constraint"),
        ("trait M {} type T {} type Box<M U> {} void f(Box<T> x) {}", "type.constraint"),
        ("trait M {} type T {} void f(T x) { M* p = &x as M*; }", "type.trait-cast"),
        ("trait M { i32 read(self) => self.n; } type T { public i32 n; trait M {} }", "type.unknown-member"),
        ("trait M {} type T { trait M if false {} } void f(T x) { M* p = &x as M*; }", "type.trait-cast"),
        ("trait M {} void f(M x) {}", "type.trait-value"),
        ("trait M {} void f(M* p) { p[0]; }", "type.pointer-size"),
        ("trait M {} type T { trait M {} } void f(T*? p) { M* q = p as M*; }", "type.trait-cast"),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        actual = [kind for *_, kind in diagnostics(result)]
        check(result.returncode == 1 and actual == [expected], f"{code}: {actual} {result.stderr.decode()}")


def check_trait_rules(executable: Path, root: Path) -> None:
    library = write(root, "private.aoo", "module data; export type Cell { i32 n; i32 get(self) => self.n; }")
    reader = write(root, "access.aoo", "module access; import data:Cell; export trait Read { i32 read(self); } "
                   "trait Read in Cell { i32 read(self) { Cell copy {n = self.n}; return copy.get(); } }")
    caller = write(root, "client.aoo", "import data:Cell; import access:Read; i32 f(Cell c) => c.read();")
    for inputs in [(library, reader, caller), (caller, reader, library)]:
        result = run(executable, "--emit", "mir", *inputs)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    valid = ("trait Into<type Zed> {} trait S { i32 f<type X, Into<X> U>(self, U u); } "
             "type T { trait S { i32 f<type Y, Into<Y> Z>(self, Z z) => 1; } } "
             "void reflect() { auto name = S:trait:name; }")
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", valid)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    cases = [
        ("trait D { i32 bad(self, type(self) other) => other.x; } "
         "type T { public i32 x; trait D {} }", ["type.unknown-member"]),
        ("trait D<type U> { i32 g(self) { auto p = &self; return p->n; } } "
         "type T { public i32 n = 1; trait D<u8> {} }", ["type.unknown-member"]),
        ("trait D { i32 g<type U>(self, U x) { auto p = &self; return p->n; } } "
         "type T { public i32 n; trait D {} } i32 f(T t) => t.g(3u8);", ["type.unknown-member"]),
        ("trait P {} trait D { i32 f(self) => g(self); } i32 g<P U>(U u) => 1; "
         "type T { trait D {} }", ["type.constraint"]),
        ("trait D { i32 wrong(self) => -self; } type T { i32 op-(self) => 1; trait D {} }", ["type.unary-operator"]),
        ("trait Number = u8 | u16; "
         "i32 describe<type T>(T v) { if T in Number { return missing(); } else { return 3; } } i32 f() => describe(1u16);", ["type.unknown-name"]),
        ("trait R {} type T { i32 n; i32 p(self) => 0; } trait R in T {} "
         "i32 f(T x) => x.n + x.p();", ["type.private-field", "type.private-field"]),
        ("trait R {} type T { i32 n; } trait R in T {} T f() => T {n = 1};", ["type.private-field"]),
        ("trait Into<type U> {} type T { trait Into<u8> {} } "
         "void g<type X, Into<X> U>(U u) {} void f(T t) { g<i32>(t); }", ["type.constraint"]),
        ("trait M {} type T {} void g<trait R, R U>(U u) {} void f(T t) { g<M>(t); }", ["type.constraint"]),
        ("trait Into<type U> {} type T { trait Into<u8> {} } "
         "type Box<type X, Into<X> U> {} void f(Box<u16, T> t) {}", ["type.constraint"]),
        ("trait M {} type T {} type Box<trait R, R U> {} void f(Box<M, T> t) {}", ["type.constraint"]),
        ("trait Show {} type M = u16!; trait Show in M {} trait Show in u16 {}", ["type.trait-mutable-target"]),
        ("trait Show {} type Box<type T> {} trait Show in Box<type T>! {}", ["type.trait-mutable-target"]),
        ("trait C { op i32(~self); op u8(~self); } type T { trait C { op i32(~self) => 2; } }", ["type.trait-required"]),
        ("trait C { op i32(~self); } type T { trait C { op i32(~self) => 2; op u8(~self) => 1; } }", ["type.trait-member"]),
        ("trait S { i32 g<type V>(self, V v); } type T { trait S { i32 g<type W>(self, W w) => 0; } } "
         "enum E for S { Some(T), None }", ["type.trait-payload"]),
        ("trait S { V g<type V>(self, V v) => v; } enum E for S { None }", ["type.trait-payload"]),
        ("trait P {} trait S { i32 f<type U>(self, U u); } "
         "type T { trait S { i32 f<P U>(self, U u) => 1; } }", ["type.trait-signature"]),
        ("trait S { i32 f<u64 N>(self); } type T { trait S { i32 f<u8 N>(self) => 1; } }", ["type.trait-signature"]),
        ("trait P {} trait Q {} trait S { i32 f<P U>(self, U u); } "
         "type T { trait S { i32 f<Q V>(self, V v) => 1; } }", ["type.trait-signature"]),
        ("trait S { i32 f<enum U>(self); } type T { trait S { i32 f<type T1>(self) => 1; } }", ["type.trait-signature"]),
        ("trait S { i32 f(self, i32 n := 3); } "
         "type T { trait S { i32 f(self, i32 k := 3) => k; } }", ["type.trait-default"]),
        ("trait S { i32 f<type U>(self); } type T { trait S { i32 f<type V := i32>(self) => 1; } }", ["type.trait-default"]),
        ("trait S { i32 f(self, i32 n); } type T { trait S { i32 f(self, i32 k) => k; } } "
         "i32 g(T t) => t.f(k := 1);", ["type.argument-name"]),
        ("trait S { i32 f<type U>(self); } type T { trait S { i32 f<type V>(self) => 1; } } "
         "i32 g(T t) => t.f<V := u8>();", ["type.argument-name"]),
        ("trait Linked { type(self)*? next; } type T { u8*? next; trait Linked {} }", ["type.trait-field"]),
        ("trait Linked { type(self)*? next; } void use(Linked* p) { auto n = p->next; }", ["type.trait-pointer-member"]),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        errors = diagnostics(result)
        actual = [kind for *_, kind in errors]
        check(result.returncode == 1 and actual == expected, f"{code}: {actual} {result.stderr.decode()}")
        if expected == ["type.trait-pointer-member"]:
            check(b"next" in result.stderr and errors[0][2] == code.index("->next") + 3,
                  "trait pointer member error should point to the field name")
        if expected == ["type.trait-field"]:
            check(b"T*?" in result.stderr and b"deferred" not in result.stderr, "wrong self type in field diagnostic")
        if expected == ["type.trait-payload"]:
            check(errors[0][2] == code.index("None") + 1, "expected the error on the payloadless variant")
        if expected == ["type.trait-mutable-target"]:
            check(errors[0][2] == code.index(" in ") + len(" in ") + 1 and b"outermost `!`" in result.stderr,
                  "expected the error and mutability hint at the implementation target")
    valid = "trait Linked { type(self)*? next; } void use(Linked* p) {}"
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", valid)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def check_trait_path_calls(executable: Path) -> None:
    basic = "trait S { i32 f(self); } type T { trait S { i32 f(self) => 1; } } "
    parametric = "trait S<type U> { i32 f(self); } type T { trait S<u8> { i32 f(self) => 1; } } "
    for code in (
        basic + "i32 call(T t) => S:f(t);",
        basic + "trait A = S; i32 call(T t) => A:f(t);",
        parametric + "i32 call(T t) => S<u8>:f(t);",
        basic + "i32 call<trait R, R U>(U t) => R:f(t); i32 use(T t) => call<S>(t);",
    ):
        result = run(executable, "--emit", "mir", "--no-std", "--literal-code", code)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    cases = (
        (basic + "trait A = S & S; i32 call(T t) => A:f(t);", "type.trait-path", b"single concrete trait"),
        (basic + "i32 call(T t) => (S & S):f(t);", "type.trait-path", b"single concrete trait"),
        (parametric + "i32 call(T t) => S:f(t);", "type.trait-path", b"compile-time arguments"),
        (parametric + "i32 call(T t) => S<>:f(t);", "type.trait-path", b"compile-time arguments"),
        ("trait S { i32 f(); } i32 call() => S:f();", "type.trait-path", b"no receiver"),
        (basic + "void call() { auto f = S:f; }", "type.trait-path", b"function value"),
        (basic + "i32 call(T* p) => S:f(p);", "type.trait-missing", b"`*p`"),
        (basic + "i32 call(u8 value) => S:f(value);", "type.trait-missing", b"does not implement"),
        (basic + "i32 call(S* p) => S:f(*p);", "type.trait-dereference", b"`->`"),
        (basic + "i32 call(T t) => S:missing(t);", "type.unknown-member", b"requested member"),
        ("trait S { i32 n; } type T { public i32 n; trait S {} } i32 call(T t) => S:n(t);",
         "type.trait-field", b"requires a value"),
        ("trait S { private i32 f(self) => 0; } type T { trait S {} } i32 call(T t) => S:f(t);",
         "type.private-field", b"private"),
        ("trait S { i32 op-(self); } void call() { auto f = S:op-; }", "type.trait-path", b"function value"),
    )
    for code, kind, message in cases:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        check(result.returncode == 1 and [error[-1] for error in diagnostics(result)] == [kind] and message in result.stderr,
              f"{code}: {result.stderr.decode()}")

    receiver = (
        "enum Color { Red } trait Tr { i32 f(self); i32 op+(self, i32 r); } "
        "type T { public i32 n; public i32 f(self) => self.n; "
        "trait Tr { i32 f(self) => self.n; i32 op+(self, i32 r) => self.n + r; } } "
        "i32 call(bool b) => "
    )
    guidance = "The receiver has no expected type. Write its type explicitly."
    for expr, marker, kind, message in (
        ("Tr:f({n = 1})", "{n = 1}", "type.argument-type", guidance),
        ("Tr:f([1])", "[1]", "type.argument-type", guidance),
        ("Tr:f(({n = 1}))", "({n = 1})", "type.argument-type", guidance),
        ("Tr:op+({n = 1}, 1)", "{n = 1}", "type.argument-type", guidance),
        ("Tr:f(void)", "void", "type.argument-type", guidance),
        ("Tr:op+(void, 1)", "void", "type.argument-type", guidance),
        ("Tr:f(Red)", "Red", "type.unknown-name", "No binding for `Red` in this context."),
        ("Tr:f((if (b) void else void))", "void", "type.null-context",
         "The `null` value requires a nullable pointer or closure type."),
    ):
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", receiver + expr + ";")
        actual = [(int(header[2]), int(header[3]), header[6], header[7], text)
                  for header, text in diagnostic_messages(result)]
        expected = [(1, len(receiver) + offset + 1, "error", kind, message)
                    for offset in range(len(expr)) if expr.startswith(marker, offset)]
        check(result.returncode == 1 and actual == expected, f"{expr}: {result.stderr.decode()}")

    for expr in ("(Tr in T):f({n = 1})", "T:f({n = 1})"):
        result = run(executable, "--emit", "mir", "--no-std", "--literal-code", receiver + expr + ";")
        check(result.returncode == 0 and not result.stderr, f"{expr}: {result.stderr.decode()}")

    code = basic + "T make() => {}; i32 call(T t) => (S in make()):f(t);"
    result = run(executable, "--emit", "mir", "--no-std", "--literal-code", code)
    check(result.returncode == 0 and result.stderr.count(b"type.unevaluated-path") == 1, result.stderr.decode())

    operators = (
        "trait S { type(self) op+(self, i32 r); type(self) op+(i32 l, self); "
        "void g(self!, i32 p1 := 1, i32 p2 := 2); } "
        "type N { public i32 n; N op+(self, i32 r) => {n = self.n + r}; "
        "N op+(i32 l, self) => {n = l + self.n}; "
        "trait S { N op+(self, i32 r) => {n = self.n + r}; N op+(i32 l, self) => {n = l + self.n}; "
        "void g(self!, i32 p1, i32 p2) {} } } "
    )
    for expression, kind, marker, message in (
        ("S:op+(nope, 1)", "type.unknown-name", "nope", b"nope"),
        ("S:op+(n, true)", "type.mismatch", "true", b"bool"),
        ("S:op+(n, 1u8)", "type.mismatch", "1u8", b"u8"),
        ("S:op+(true, n)", "type.mismatch", "true", b"bool"),
        ("S:op+(true, 1u8)", "type.trait-missing", "true", b"bool"),
        ("S:op+(pointer, 1)", "type.trait-missing", "pointer", b"`*p`"),
        ("S:g(p2 := 5, n!)", "type.argument-style", "n!", b"positional argument"),
        ("S:g(p2 := 5)", "type.argument-count", "(p2", b"receiver"),
    ):
        prefix = operators + "void call(N! n, N* pointer) { "
        code = prefix + expression + "; }"
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        actual = [(line, column, code) for _, line, column, _, _, code in diagnostics(result)]
        check(actual == [(1, len(prefix) + expression.index(marker) + 1, kind)] and message in result.stderr,
              f"{expression}: {result.stderr.decode()}")

    enum_receiver = ("enum N { One, N op+(self, i32 r) => N:One; } trait S { type(self) op+(self, i32 r); } "
                     "trait S in N { N op+(self, i32 r) => N:One; } N call() => ")
    for path in ("(S in N)", "N"):
        result = run(executable, "--emit", "mir", "--literal-code", enum_receiver + f"{path}:op+(One, 1);")
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    code = enum_receiver + "S:op+(One, 1);"
    result = run(executable, "--emit", "types", "--literal-code", code)
    check([(column, kind) for _, _, column, _, _, kind in diagnostics(result)]
          == [(code.rindex("One") + 1, "type.unknown-name")], result.stderr.decode())

    for path in ("S", "(S in N)", "N"):
        for receiver in (0, 1):
            expression = "n"
            for _ in range(40):
                operands = f"{expression}, 1" if receiver == 0 else f"1, {expression}"
                expression = f"{path}:op+({operands})"
            code = operators + f"N nested(N n) => {expression};"
            result = run(executable, "--emit", "mir", "--no-std", "--literal-code", code)
            check(result.returncode == 0 and not result.stderr, f"{path}, receiver {receiver}: {result.stderr.decode()}")

    contextual = (
        operators
        + "trait Scale { i32 op*<type U>(self, U factor); } "
        "trait Scale in N { i32 op*<type U>(self, U factor) => self.n * (factor as i32); } "
        "trait Text { i32 op-(self, u16[2] text); } "
        "trait Text in N { i32 op-(self, u16[2] text) => self.n; } "
        "trait Maybe { i32 op/(self, N*? pointer); } "
        "trait Maybe in N { i32 op/(self, N*? pointer) => self.n; } "
        "N right(N n) => S:op+(1, n); N left(N n) => S:op+(n, 1); "
        "N withInitializer() => (S in N):op+({n = 1}, 1); "
        "N withRightInitializer() => N:op+(1, {n = 1}); "
        "N withBranch(N n, bool flag) => S:op+(n, if (flag) 1 else 2); "
        "N withExplicitBranch(N n, bool flag) => (S in N):op+(n, if (flag) 1i32 else -2); "
        "i32 withQuoted(N n) => Text:op-(n, \"ab\"); i32 withVoid(N n) => Maybe:op/(n, void); "
        "i32 generic(N n) => Scale:op*<i32>(n, 2) + Scale:op*(n, 2i32) + (Scale in N):op*(n, 2i32); "
        "N rightPack(N n, i32... values) => S:op+(...values, n); "
        "N leftPack(N n, i32... values) => (S in N):op+(n, ...values); "
        "N expanded(N n) => leftPack(rightPack(n, 1), 2);"
    )
    result = run(executable, "--emit", "mir", "--no-std", "--literal-code", contextual)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def check_contextual_operators(executable: Path) -> None:
    setup = (
        "enum C { Red, Blue(i32) } type Data { public i32 n; } "
        "type Bytes { u8!* data; "
        "u8[] op[..](self, usize..usize r) => self.data[r.start..r.end]; "
        "u8![] op[..]!(self!, usize..usize r) => self.data[r.start..r.end]; } "
        "V pick<type V>(i32 x) => x as V; V pickd<type V := i32>(i32 x) => x as V; "
    )
    parameters = (("+", "C"), ("/", "u8[]"), ("-", "u8![]"), ("&", "i64"), ("*", "Data"), ("|", "Data*?"), ("^", "i32[2]"))
    operands = (
        ("+", "Red"), ("+", "Blue(1)"), ("+", "(if (q) Red else Blue(1))"),
        ("/", '"ab"'), ("/", '(if (q) "ab" else "cd")'), ("-", "x[0..2]"),
        ("&", "pick(3)"), ("&", "pickd(3)"), ("&", "(if (q) 1 else 2)"),
        ("&", "(if (q) 1i64 else 2)"), ("&", "(match key { 0 => 1; else => 2; })"),
        ("&", "3"), ("*", "{n = 1}"), ("|", "void"), ("^", "[1, 2]"),
    )
    for forms in ((0,), (1,), (0, 1)):
        def methods(generic: bool = False) -> str:
            signatures: list[str] = []
            for op, parameter in parameters:
                if generic and op == "+":
                    parameter = "U"
                for receiver in forms:
                    args = f"self, {parameter} other" if receiver == 0 else f"{parameter} other, self"
                    signatures.append(f"i32 op{op}({args})")
            return "".join(item + (" => 1; " if generic else "; ") for item in signatures)

        declarations = methods()
        bodies = declarations.replace(";", " => 1;")
        trait = f"trait S {{ {declarations} }} "
        for flavour, definitions in (
            ("paths", trait + f"type N {{ i32 data; {bodies} trait S {{ {bodies} }} }} "),
            ("own", f"type N {{ i32 data; {bodies} }} "),
            ("trait", trait + f"type N {{ i32 data; trait S {{ {bodies} }} }} "),
            ("generic", f"type Box<type U> {{ i32 data; {methods(True)} }} type N = Box<C>; "),
        ):
            expressions: list[str] = []
            for op, operand in operands:
                for receiver in forms:
                    left, right = ("n", operand) if receiver == 0 else (operand, "n")
                    if flavour == "paths":
                        expressions.extend(f"{path}:op{op}({left}, {right});" for path in ("S", "(S in N)", "N"))
                    else:
                        if receiver == 1 and op in ("*", "^"):
                            left = f"({left})"
                        expressions.append(f"({left} {op} {right});")
            source = setup + definitions + "void use(N n, bool q, Bytes! x, u8 key) { " + " ".join(expressions) + " }"
            result = run(executable, "--emit", "mir", "--literal-code", source)
            check(result.returncode == 0 and not result.stderr, f"{flavour} {forms}: {result.stderr.decode()}")

            for path in ("(S in N)", "N") if flavour == "paths" else ("",):
                receiver = forms[0]
                for operand, kind in (("true", "type.mismatch" if path else "type.binary-operator"), ("Green", "type.unknown-name")):
                    left, right = ("n", operand) if receiver == 0 else (operand, "n")
                    call = f"{path}:op+({left}, {right})" if path else f"{left} + {right}"
                    prefix = setup + definitions + "void bad(N n) { "
                    result = run(executable, "--emit", "types", "--literal-code", prefix + call + "; }")
                    errors = [(column, code) for _, _, column, _, _, code in diagnostics(result)]
                    expected = len(prefix) + (call.index(operand) if kind != "type.binary-operator" else 0) + 1
                    check(errors == [(expected, kind)], f"{flavour} {forms} {call}: {result.stderr.decode()}")

                branch = "(if (missingCondition) Red else Blue(1))"
                left, right = ("n", branch) if receiver == 0 else (branch, "n")
                call = f"{path}:op+({left}, {right})" if path else f"{left} + {right}"
                source = setup + definitions + f"void badBranch(N n) {{ {call}; }}"
                result = run(executable, "--emit", "types", "--literal-code", source)
                errors = [(column, code) for _, _, column, _, _, code in diagnostics(result)]
                check(errors == [(source.index("missingCondition") + 1, "type.unknown-name")],
                      f"{flavour} {forms} {call}: {result.stderr.decode()}")

            if flavour != "paths":
                for receiver in forms:
                    for op, operand, spelling in (("&", "k", b"`i32`"), ("/", "s", b"`u8![]`")):
                        left, right = ("n", operand) if receiver == 0 else (operand, "n")
                        source = setup + definitions + f"void bad(N n, i32 k, u8![] s) {{ {left} {op} {right}; }}"
                        result = run(executable, "--emit", "types", "--literal-code", source)
                        check([d[-1] for d in diagnostics(result)] == ["type.binary-operator"] and spelling in result.stderr,
                              f"{flavour} {forms}: {result.stderr.decode()}")

    extra = setup + (
        "type Change { Change op+(self, C shade) => {}; Change op/(self, u8[] text) => {}; "
        "bool op==(self, C shade) => true; bool op<(self, C shade) => true; bool op>(self, u8[] text) => true; } "
        "void use(Change! m) { m += Red; m /= \"ab\"; m == Red; m < Red; m > \"ab\"; } "
        "Change folded<type... Ts>(Ts... values) => ...+(values); Change runFold(Change m) => folded(m, C:Red); "
    )
    extra += "i32 builtin(i32 a, i32 b, i32* p) { auto q = p + 1; return (a + b * 2) + ((q - p) as i32); }"
    result = run(executable, "--emit", "mir", "--literal-code", extra)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    result = run(executable, "--emit", "types", "--literal-code", setup + "void bad() { Red + Red; }")
    check(result.returncode == 1 and {d[-1] for d in diagnostics(result)} == {"type.unknown-name"}, result.stderr.decode())


def check_operator_operand_diagnostics(executable: Path) -> None:
    setup = (
        "enum C { Red, Blue(i32) } type Q { public i32 n; } "
        "type M { public i32 n; "
        "M op-(self, Q v) => {n = v.n}; i32 op*(self, Q v) => 1; i32 op*(Q v, self) => 1; "
        "i32 op&(self, i64 v) => 1; i32 op|(self, i8 v) => 1; "
        "i32 op^(self, i32[2] v) => 1; i32 op+(self, C v) => 1; "
        "public i32 field(self, Q v) => 1; public i32 number(self, i64 v) => 1; public i32 small(self, i8 v) => 1; "
        "public i32 array(self, i32[2] v) => 1; public i32 color(self, C v) => 1; } "
    )
    prefix = setup + "void bad(M! m, i32 k) { "

    def sole_error(source: str, kind: str) -> int:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", source)
        issues = diagnostics(result)
        check([(line, code) for _, line, _, _, _, code in issues] == [(1, kind)], f"{source}: {result.stderr.decode()}")
        return issues[0][2]

    contextual = (
        ("m - @", "{x = 1}", "field", "type.initializer-field"),
        ("(@) * m", "{x = 1}", "field", "type.initializer-field"),
        ("m * @", "{x = 1}", "field", "type.initializer-field"),
        ("m - @", "{}", "field", "type.missing-field"),
        ("m - @", "{n = true}", "field", "type.mismatch"),
        ("m - @", "{n = nope}", "field", "type.unknown-name"),
        ("m ^ @", "[nope, 2]", "array", "type.unknown-name"),
        ("m - @", "{n = 1, n = 2}", "field", "type.duplicate-field"),
        ("m ^ @", "[1]", "array", "type.initializer-count"),
        ("m ^ @", "[1, 2, 3]", "array", "type.initializer-count"),
        ("m & @", "{n = 1}", "number", "type.initializer"),
        ("m & @", "[1, 2]", "number", "type.initializer"),
        ("m + @", "{n = 1}", "color", "type.enum-initializer"),
        ("m + @", "[1]", "color", "type.enum-initializer"),
        ("m & @", "void", "number", "type.null-context"),
        ("m + @", "void", "color", "type.null-context"),
        ("m | @", "300", "small", "type.literal-range"),
        ("m | @", "1.5", "small", "type.literal-type"),
        ("m + @", "5", "color", "type.literal-type"),
        ("m + @", "Blue", "color", "type.variant-payload"),
        ("m + @", "Red(1)", "color", "type.variant-payload"),
        ("m + @", "Blue(true)", "color", "type.mismatch"),
        ("m + @", "Green", "color", "type.unknown-name"),
        ("m -= @", "{x = 1}", "field", "type.initializer-field"),
    )
    for operator, operand, method, kind in contextual:
        call = f"m.{method}({operand})"
        expression = operator.replace("@", operand)
        expected = sole_error(prefix + call + "; }", kind) - call.index(operand)
        column = sole_error(prefix + expression + "; }", kind) - operator.index("@")
        check(column == expected, f"{expression}: expected operand column {expected}, got {column}")

    for expression in ("({x = 1}) - m", "void + m", "k + {n = 1}", "k + [1]", "k + void",
                       "({n = 1}) + {n = 2}", "void + void", "m & k"):
        column = sole_error(prefix + expression + "; }", "type.binary-operator")
        check(column == len(prefix) + 1, f"{expression}: diagnostic at column {column}")
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", prefix + "m & k; }")
    check(b"`M`" in result.stderr and b"`i32`" in result.stderr, result.stderr.decode())
    for expr in ("m + nope", "k + Red", "Red + Red"):
        errors = [i for i in range(len(expr)) if expr.startswith("nope", i) or expr.startswith("Red", i)]
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", prefix + expr + "; }")
        check([(col, kind) for _, _, col, _, _, kind in diagnostics(result)]
              == [(len(prefix) + i + 1, "type.unknown-name") for i in errors], result.stderr.decode())

    for source in (
        setup + "M bad<type V>(V m) => m - {x = 1}; M call(M m) => bad(m);",
        setup + "M folded<type... Ts>(Ts... xs) => ...-(if (type(xs) == M) xs else ({x = 1})); "
                "M call(M m, i32 n) => folded(m, n);",
        "type Q { public i32 n; } trait Sub { i32 op-(self, Q v); } "
        "type M { trait Sub { i32 op-(self, Q v) => 1; } } i32 bad(M m) => m - {x = 1};",
    ):
        column = sole_error(source, "type.initializer-field")
        check(column == source.rindex("x = 1") + 1, f"initializer field at column {column}: {source}")


def check_builtin_operator_lookup(executable: Path) -> None:
    header = (
        "type Coupon { public i32 amount; } trait Mixed { "
        "i32 op+(self, u8 n); i32 op+(u8 n, self); i32 op-(self, i32* p); "
        "i32 op*(i32* p, self); i32 op<<(self, i32 n); i32 op<<(u8 n, self); "
        "i32 op&(self, f32 n); i32 op&(f32 n, self); bool op<(self, Coupon c); bool op>(self, u8 n); bool op==(self, Coupon c); } "
        "trait Mixed in i32 { "
        "i32 op+(self, u8 n) => 1; i32 op+(u8 n, self) => 2; i32 op-(self, i32* p) => 3; "
        "i32 op*(i32* p, self) => 4; i32 op<<(self, i32 n) => 5; i32 op<<(u8 n, self) => 6; "
        "i32 op&(self, f32 n) => 7; i32 op&(f32 n, self) => 8; bool op<(self, Coupon c) => true; bool op>(self, u8 n) => true; "
        "bool op==(self, Coupon c) => true; } "
    )
    program = header + (
        "void checked(i32 k, u8 u, f32 f, Coupon c, i32* p, i32* q) { "
        "k + u; u + k; k - p; (p * k); k << k; u << k; k & f; f & k; k > u; u < k; "
        "k < c; c > k; k <= c; c >= k; k == c; c == k; k != c; c != k; "
        "i32* l = p + k, r = k + p, s = p - k; isize d = p - q; bool same = p == q; "
        "i32 shift = k << u; u8 wide = u << 1; }"
    )
    same = (
        "trait Same { u8 op+(self, i32 r); } trait Same in i32 { u8 op+(self, i32 r) => 1; } "
        "i32 sum(i32 k) => (k + k) + (k + 1);"
    )
    unsized = (
        "trait Offset { i32 op+(self, void* p); i32 op+(void* p, self); } "
        "trait Offset in i32 { i32 op+(self, void* p) => 1; i32 op+(void* p, self) => 2; } "
        "i32 left(i32 k, void* p) => k + p; i32 right(i32 k, void* p) => p + k;"
    )
    oversized_literal = (
        "trait Large { bool op<(self, u16 r); } trait Large in u8 { bool op<(self, u16 r) => true; } "
        "bool left(u8 k) => k < 300; bool right(u8 k) => 300 > k;"
    )
    for source in (program, same, unsized, oversized_literal):
        result = run(executable, "--emit", "mir", "--no-std", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    for source, kind in (
        ("void bad(i32 k, u8 u) { k + u; }", "type.mismatch"),
        ("void bad(i32 k) { k << k; }", "type.literal-shift"),
        ("void bad(i32 k, f32 f) { k & f; }", "type.literal-integer"),
        (header + "trait More { i32 op+(self, u8 n); } trait More in i32 { i32 op+(self, u8 n) => 9; } "
         "void bad(i32 k, u8 u) { k + u; }", "type.ambiguous-operator"),
        (header + "trait More { bool op<(self, Coupon c); } trait More in i32 { bool op<(self, Coupon c) => false; } "
         "void bad(i32 k, Coupon c) { c > k; }", "type.ambiguous-operator"),
        ("type X { i32 op+(self, i32 n) => 1; } trait Plus { i32 op+(self, u8 n); } "
         "trait Plus in X { i32 op+(self, u8 n) => 2; } void bad(X x, u8 u) { x + u; }",
         "type.binary-operator"),
    ):
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", source)
        check([d[-1] for d in diagnostics(result)] == [kind], result.stderr.decode())


def check_nested_operators(executable: Path) -> None:
    common = "N gen<type T>(T value) => {n = 1}; "
    for both in (False, True):
        requirements = "type(self) op+(self, i32 r); type(self) m(self); "
        operators = "N op+(self, i32 r) => {n = r}; "
        if both:
            requirements += "type(self) op+(i32 l, self); "
            operators += "N op+(i32 l, self) => {n = l}; "
        setup = (f"trait S {{ {requirements} }} type N {{ public i32 n; {operators} public N own(self) => {{n = self.n}}; "
                 f"public i32 i(self) => self.n; trait S {{ {operators} N m(self) => {{n = self.n}}; }} }} ") + common
        for path in ("S", "(S in N)", "N"):
            bodies: list[str] = []
            for index, wrapper in enumerate(("S:m(@)", "(@).own()", "gen(@)", "if (q) @ else n.own()",
                                             "match key { 0 => @; else => n.own(); }")):
                expression = "n.own()"
                for _ in range(40):
                    expression = f"{path}:op+({wrapper.replace('@', expression)}, 1)"
                bodies.append(f"N nested{index}(N n, bool q, u8 key) => {expression}; ")
            result = run(executable, "--emit", "mir", "--literal-code", setup + "".join(bodies))
            check(result.returncode == 0 and not result.stderr, f"{path}, both forms {both}: {result.stderr.decode()}")
        if both:
            for pattern in ("(@).own() + 1", "gen(@) + 1", "(if (q) @ else n.own()) + 1", "n.own() + (@).i()"):
                expression = "n.own()"
                for _ in range(40):
                    expression = pattern.replace("@", expression)
                result = run(executable, "--emit", "mir", "--literal-code", setup + f"N nested(N n, bool q) => {expression};")
                check(result.returncode == 0 and not result.stderr, f"{pattern}: {result.stderr.decode()}")


def check_nested_contextual_operators(executable: Path) -> None:
    for both in (False, True):
        forms = "A op&(self, i32 r) => {n = r}; "
        if both:
            forms += "A op&(i32 l, self) => {n = l}; A op*(self, i32 r) => {n = r}; A op*(i32 l, self) => {n = l}; "
        setup = ("type A { public i32 n; public A own(self) => {n = self.n}; public i32 i(self) => self.n; "
                 "A op|(self, i32 r) => {n = r}; " + forms + "} type T = A; ")
        operations = ("a.own() & @", "A:op&(a.own(), @)", "T:op*(a.own(), @)", "A:op|(a.own(), @)") if both else ("a.own() & @",)
        for operation in operations:
            for branch in ("(if (q) (#).i() else 2)", "(match key { 0 => (#).i(); else => 2; })",
                           "(if (q) { break (#).i(); } else 2)"):
                expression = "a.own()"
                for _ in range(40):
                    expression = operation.replace("@", branch.replace("#", expression))
                source = setup + f"A nested(A a, bool q, u8 key) => {expression};"
                result = run(executable, "--emit", "mir", "--no-std", "--literal-code", source)
                check(result.returncode == 0 and not result.stderr, f"{both}, {operation}, {branch}: {result.stderr.decode()}")


def check_contextual_comparisons(executable: Path) -> None:
    cases = (
        ("i64", "<", ("if (b) 1 else 2", "match k { 1 => 1; else => 2; }", "if (b) 1i64 else 2")),
        ("u8[]", ">", ('if (b) "ab" else "cd"',)),
        ("C", "==", ("if (b) Red else Blue(1)", "match k { 1 => Red; else => Blue(1); }",
                      "if (b) { break Red; } else Blue(1)")),
    )
    for parameter, operation, operands in cases:
        operators = ("==",) if operation == "==" else (operation, "==")
        declarations = " ".join(f"bool op{op}(self, {parameter} v);" for op in operators)
        defaults = " ".join(f"bool op{op}(self, {parameter} v) => true;" for op in operators)
        parts: list[str] = []
        for operand in operands:
            for op in (("==", "!=") if operation == "==" else (operation, operation + "=")):
                reverse = op.replace("<", ">") if "<" in op else op.replace(">", "<")
                parts.extend((f"m {op} ({operand});", f"({operand}) {reverse} m;"))
        expressions = " ".join(parts)
        for owner, definition in (
            ("M", f"type M {{ {defaults} }}"),
            ("M", f"type M {{}} trait Compare {{ {declarations} }} trait Compare in M {{ {defaults} }}"),
            ("i32", f"trait Compare {{ {declarations} }} trait Compare in i32 {{ {defaults} }}"),
        ):
            source = f"enum C {{ Red, Blue(i32) }} {definition} void probe({owner} m, i32 k, bool b) {{ {expressions} }}"
            result = run(executable, "--no-std", "--emit", "mir", "--literal-code", source)
            check(result.returncode == 0 and not result.stderr, result.stderr.decode())
            source = (f"enum C {{ Red, Blue(i32) }} {definition} void generic<type T>(T m, i32 k, bool b) {{ {expressions} }} "
                      f"void probe({owner} m, i32 k, bool b) {{ generic(m, k, b); }}")
            result = run(executable, "--no-std", "--emit", "mir", "--literal-code", source)
            check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    prefix = ("enum C { Red, Blue(i32) } type M { bool op==(self, C v) => true; bool op<(self, i64 v) => true; "
              "public bool equal(self, C v) => true; public bool less(self, i64 v) => true; } "
              "bool f(M m, bool b) => ")
    for expression, method, arm, marker, kind in (
        ("m == (@)", "equal", "if (b) Red else Green", "Green", "type.unknown-name"),
        ("(@) != m", "equal", "match key { 1 => Red; else => Green; }", "Green", "type.unknown-name"),
        ("m < (@)", "less", "if (b) 1 else true", "true", "type.mismatch"),
        ("(@) > m", "less", "if (b) { break 1; } else true", "true", "type.mismatch"),
    ):
        setup = prefix.replace("bool b)", "bool b, i32 key)")
        for call in (expression.replace("@", arm), f"m.{method}({arm})"):
            result = run(executable, "--no-std", "--emit", "types", "--literal-code", setup + call + ";")
            check([(line, col, code) for _, line, col, _, _, code in diagnostics(result)]
                  == [(1, len(setup) + call.rindex(marker) + 1, kind)], result.stderr.decode())

    builtin = "bool f(u16 k, bool b) => k <= (if (b) 1 else 2) && (match k { 0 => 1; else => 2; }) >= k;"
    result = run(executable, "--no-std", "--emit", "mir", "--literal-code", builtin)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    for source, kind in (
        ("bool f(i32 k, bool b) => k == (if (b) 1 else 2);", "type.comparison"),
        ("enum C { Red, Blue } bool f(C c, bool b) => c == (if (b) Red else C:Blue);", "type.unknown-name"),
        ("type A { bool op<(self, B b) => true; } type B { bool op>(self, A a) => true; } "
         "bool f(A a, B b) => a < b;", "type.ambiguous-operator"),
        ("type M { bool op<(self, i64 r) => true; bool op==(self, u64 r) => true; } "
         "bool f(M m, bool b) => m <= (if (b) 1 else 2);", "type.comparison"),
        ("type M { bool op<(self, i64 r) => true; } bool f(M m, i32 n) => m < n;", "type.comparison"),
    ):
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", source)
        check([code for _, _, _, _, _, code in diagnostics(result)] == [kind], result.stderr.decode())


def check_missing_operand_context(executable: Path) -> None:
    nullable = "void f(bool b, i32 k, i32*? u, i32* p) { "
    comparisons = ("({n = 1}) == {n = 2}", "({n = 1}) < {n = 2}", "void == void", "void <= void",
                   "void != void", "void > void", "void >= void", "[1] == [1]", "void < 1", "({n = 1}) == 1")
    cases = [(nullable, f"auto a = {expr};", expr, "type.comparison") for expr in comparisons]
    for op in ("+", "-", "*", "/", "%", "<<", ">>", "&", "^", "|"):
        expr = f"(void) {op} (void)"
        cases.append((nullable, f"auto a = {expr};", expr, "type.binary-operator"))
    for expression in (
        "-void", "+void", "!void", "*void", "&void", "~void", "void++", "void--", "void!", "void??", "void && true",
        "b && void", "void as i32", "void.x", "void->x", "void[0]", "void(1)", "in void", "void..void",
        "if (b) void else void", "u == (if (b) void else p)", "k == void",
    ):
        cases.append((nullable, f"auto a = {expression};", "void", "type.null-context"))
    for expression, operand in (
        ("-{n = 1}", "{n = 1}"), ("!{n = 1}", "{n = 1}"), ("-[1]", "[1]"),
        ("({n = 1}) && true", "{n = 1}"), ("true || {n = 1}", "{n = 1}"), ("if ({n = 1}) 1 else 2", "{n = 1}"),
        ("({n = 1}) as i32", "{n = 1}"), ("({n = 1}).n", "{n = 1}"), ("({n = 1})[0]", "{n = 1}"), ("([1])[0]", "[1]"),
    ):
        cases.append((nullable, f"auto a = {expression};", operand, "type.initializer"))
    cases.extend((
        (nullable, "if void {}", "void", "type.null-context"),
        (nullable, "for i32 i in void {}", "void", "type.null-context"),
        (nullable, "void;", "void", "type.null-context"),
        (nullable, "[1];", "[1]", "type.initializer"),
        (nullable, "auto a = void + void;", "void + void", "type.binary-operator"),
        (nullable, "auto a = void;", "void", "type.null-context"),
        (nullable, "auto a = {n = 1};", "{n = 1}", "type.initializer"),
        (nullable, "auto a = dup void;", "void", "type.null-context"),
        ("void g<type T>(T x) { ", "auto a = -{n = 1};", "{n = 1}", "type.initializer"),
        ("void g<type T>(T x) { ", "auto a = void == void;", "void == void", "type.comparison"),
        ("void g<type T>(T x) { ", "auto a = 1 + {n = 1};", "1 + {n = 1}", "type.binary-operator"),
    ))
    for prefix, body, marker, kind in cases:
        starts = [i for i in range(len(body)) if body.startswith(marker, i)]
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", prefix + body + " }")
        check([(line, col, code) for _, line, col, _, _, code in diagnostics(result)]
              == [(1, len(prefix) + i + 1, kind) for i in starts], f"{body}: {result.stderr.decode()}")

    legal = ("void f(i32*? u, []i32()? c) { bool a = u == void; bool b = u == (void); bool d = (void) != c; "
             "i32*?! p = void; []i32()? callable = void; p = (void); f((void), void); } "
             "void delayed<type T>(T x) { x + void; bool absent = x == void; } "
             "i32 selected() => if (true) 1 else (void + void); "
             "i32 selectedGeneric<type T>() => if (true) 1 else (void == void);")
    result = run(executable, "--no-std", "--emit", "types", "--literal-code", legal)
    check(result.returncode == 0 and not diagnostics(result), result.stderr.decode())


def check_nested_comparisons_and_lambdas(executable: Path) -> None:
    setup = ("type A { public i32 n; public A own(self) => {n = self.n}; public i32 i(self) => self.n; "
             "A op&(self, i32 v) => {n = v}; bool op<(self, i32 v) => self.n < v; } "
             "i32 asNumber(bool value) => if (value) 1 else 2; ")
    for count, pattern, returns in (
        (40, "a.own() < (if (q) asNumber(@) else 2)", "bool"),
        (40, "a.own() < (match key { 0 => asNumber(@); else => 2; })", "bool"),
        (40, "a.own() & (if (q) ([]i32() { return 1; })() + (@).i() else 2)", "A"),
        (40, "a.own() & (if (q) ([]i32() { return ([]i32() { return 1; })(); })() + (@).i() else 2)", "A"),
        (40, "a.own() & (if (q) ([]i32(i32*? p) { i32* v = p else return 1; return *v; })(void) + (@).i() else 2)", "A"),
        (40, "a.own() & (if (q) ([]i32(bool b) { for (u8! i = 0; i < 2; i++) { if b { continue; } break; } "
             "return 1; })(q) + (@).i() else 2)", "A"),
    ):
        expression = "q" if returns == "bool" else "a.own()"
        for _ in range(count):
            expression = pattern.replace("@", expression)
        source = setup + f"{returns} f(A a, bool q, u8 key) => {expression};"
        result = run(executable, "--no-std", "--emit", "mir", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, f"{pattern}: {result.stderr.decode()}")


def check_trait_instances(executable: Path, root: Path) -> None:
    unused = ("trait D<type U> { i32 f(self, U u) => u as i32; U literal(self) => 5; } "
              "trait M { i32 f<type U>(self, U u) => u as i32; } "
              "trait Field<type U> { U value; i32 read(self) => self.value as i32; }")
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", unused)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    path = "type T { public i32 f() => 42; } T make() => T {}; i32 main() => make():f();"
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", path)
    messages = [(header[6], header[7]) for header, _ in diagnostic_messages(result)]
    check(result.returncode == 0 and messages == [("warning", "type.unevaluated-path")],
          result.stderr.decode())

    client = Path(__file__).resolve().parent / "run" / "trait_order_client.aoo"
    missing = write(root, "missing_impl.aoo", "module requirements; export trait H { i32 h(self); } "
                    "export trait D<H U> { i32 g(self, U u); } export type Q {}")
    for inputs in ((client, missing), (missing, client)):
        result = run(executable, "--emit", "types", "--no-std", *inputs)
        errors = [(source, kind) for source, *_, kind in diagnostics(result)]
        check(result.returncode == 1 and errors == [(str(client), "type.constraint")], result.stderr.decode())

    constrained = "trait H {} trait D<H U> {} type Q {} "
    wrapped = "trait H {} type W<H U> {} type Q {} "
    cases = [
        ("trait D<type U> { i32 g(self, U u) => u as i32; } type Q {} type T { trait D<Q> {} }", ["type.cast"]),
        ("trait D { i32 g<type U>(self, U u) => u as i32; } type Q {} type T { trait D {} } "
         "i32 bad(T t, Q q) => t.g(q);", ["type.cast"]),
        ("trait D<type U> { i32 g(self, U u) => self.e(); } type T { public i32 e(self) => 1; trait D<u8> {} }",
         ["type.unknown-member"]),
        ("trait D { i32 g<type U>(self, U u) => type(self):zz(); } type T { public i32 zz() => 1; trait D {} } "
         "i32 f(T t) => t.g(1u8);", ["resolve.type-member"]),
        ("trait D<type U> { i32 g(self) => self:zz(); }", ["resolve.type-member"]),
        ("trait D { i32 g<type U>(self) => type(self):zz(); }", ["resolve.type-member"]),
        ("trait D<type U> { i32 g(self) { auto p = &self; return p->n; } }", ["type.unknown-member"]),
        (constrained + "type T { trait D<Q> {} }", ["type.constraint"]),
        (constrained + "type T { trait D<i32> {} }", ["type.constraint"]),
        (constrained + "type T { trait D<T> {} }", ["type.constraint"]),
        (constrained + "trait DQ = D<Q>; type T { trait DQ {} }", ["type.constraint"]),
        (constrained + "trait A<type X> = D<X>; type T { trait A<Q> {} }", ["type.constraint"]),
        (constrained + "type W<type U> { trait D<U> {} } void f(W<Q> q) {}", ["type.constraint"]),
        (constrained + "type W<type U> {} trait D<Q> in W<u8> {}", ["type.constraint"]),
        ("trait H { i32 h(self); } trait D<H U> { i32 g(self, U u); } type T {} type Q {} "
         "trait D<Q> in T { i32 g(self, Q u) => u.h(); } i32 f(T t, Q q) => t.g(q);", ["type.constraint"]),
        (wrapped + "trait P<type U> { i32 f(self, U u) => 1; } type T { trait P<W<Q>> {} }", ["type.constraint"]),
        (wrapped + "trait P { i32 f(self) => 1; } trait P in W<Q> {}", ["type.constraint"]),
        ("type T {} i32 k<type U>() => U:zz(); i32 f() => k<T>();", ["resolve.type-member"]),
        ("type T {} i32 k(T t) => t:zz();", ["resolve.type-member"]),
        ("trait S { i32 f() => 1; } type T { trait S {} } i32 k<type U>() => U:f(); i32 g() => k<T>();",
         ["resolve.type-member"]),
        ("trait S { i32 f(self) => 1; } type T { trait S {} } i32 k(T t) => t:f(t);", ["resolve.type-member"]),
        ("trait D { i32 f() => 1; i32 g(self) { self:zz(); type(self):zz(); self:f(); return (D in type(self)):f(); } }",
         ["resolve.type-member"] * 3),
        ("trait E { i32 e(self); } trait D { i32 g(self) => (E in self).e(); } type T { trait D {} }",
         ["type.trait-missing"]),
        ("trait E<type U> { i32 e(self) => 1; } trait D { i32 g(self) => (E<i32> in self).e(); } "
         "type T { trait E<u8> {} trait D {} }", ["type.trait-missing"]),
        ("trait E { i32 e(self); } trait D { i32 g(self) { if E in self { return self.e(); } return 0; } } "
         "type T { trait E { i32 e(self) => 1; } trait D {} }", ["type.unknown-member"]),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        actual = [kind for *_, kind in diagnostics(result)]
        check(result.returncode == 1 and actual == expected, f"{code}: {actual} {result.stderr.decode()}")


def check_trait_specialization(executable: Path) -> None:
    positive = ("trait P {} trait D { i32 f(self) => g(self); } i32 g<P U>(U u) => 1; "
                "type T { trait D {} trait P {} }")
    result = run(executable, "--emit", "mir", "--literal-code", positive)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    value = "i32 f<type U, U X>() => 1; "
    apply = "i32 apply<[]i32() F>() => F(); "
    cases = [
        (value + "i32 main() => f<i32[], 5>();", "type.comptime-parameter"),
        ("i32 f<type U, U X := 0>() => 1; i32 main() => f<i32[]>();", "type.comptime-parameter"),
        ("type B<type U, U X> {} void f(B<u8[], 0> b) {}", "type.comptime-parameter"),
        ("trait H<type U, U X> {} type B { trait H<i32[], 0> {} }", "type.comptime-parameter"),
        ("type B<type U> { public i32 f<U X>(self) => 1; } i32 g(B<u8[]> b) => b.f<0>();", "type.comptime-parameter"),
        (value + "i32 main() => f<i32, true>();", "type.mismatch"),
        (value + "i32 main() => f<i32, 5u8>();", "type.mismatch"),
        (value + "i32 g(i32 x) => f<i32, x>();", "type.comptime-value"),
        ("i32 f<type U, U[2] X>() => 1; i32 main() => f<u8, [2, true]>();", "type.mismatch"),
        ("i32 f<type U, U N>(U y) => N; i32 main() => f<N := false>(1i32);", "type.mismatch"),
        ("type W<type U> { public i32 f<U X>(U u) => 1; } i32 main() => W:f<true>(3u8);", "type.mismatch"),
        ("i32 f<type U, U N>(u8[N] a) => 1; i32 g(u8[1] a) => f<i32[]>(a);", "type.comptime-parameter"),
        ("i32 f<type U, U N>(u8[N] a) => 1; i32 g(u8[2] a) => f<i32, 2>(a);", "type.array-length"),
        ("i32 f<type U, U N>(u8[N] a) => 1; i32 g(u8[256] a) => f<u8>(a);", "type.array-length"),
        ("trait H<type U> { i32 g<U X>(self); } type B { trait H<i32> { i32 g<u8 Y>(self) => 1; } }",
         "type.trait-signature"),
        ("trait H<type U> { i32 g<U X>(self); } type B { trait H<i32> { i32 g<i32 Y>(self) => Y; } } "
         "i32 h(B b) => b.g<true>();", "type.mismatch"),

        ("type B { i32 op+<type V>(self, V v) => 5; } i32 f(B b) => b + 1;", "type.deduction-missing"),
        ("type B { i32 op+<type V>(self, i32 v) => 5; } i32 f(B b) => B:op+(b, 1i32);", "type.deduction-missing"),
        ("type B { i32 n = 8; i32* op[]<type V>(self, usize v) => &self.n; } i32 f(B b) => b[0];",
         "type.deduction-missing"),
        ("type B { bool op if<type U>(self) => true; } i32 f(B b) { if b { return 0; } return 1; }",
         "type.deduction-missing"),
        ("trait H { bool op==<type U>(self, i32 x); } type T { trait H { bool op==<type V>(self, i32 x) => true; } } "
         "bool f(T t) => t == 5;", "type.deduction-missing"),
        ("trait H { i32 op+<type T>(self, u8 t); } type B { trait H { i32 op+<type X>(self, u8 x) => 3; } } "
         "enum M for H { V(B) } i32 f(M m) => m + 1u8;", "type.deduction-missing"),
        ("trait E {} type B { i32 op+<E T>(self, T t) => 5; } i32 f(B b) => b + 1u8;", "type.constraint"),
        ("trait E {} type B { i32 op+<E T>(T t, self) => 5; } i32 f(B b) => 1u8 + b;", "type.constraint"),
        ("trait E {} type B { i32 op+<E T>(self, T t) => 5; } i32 f(B b) => B:op+(b, 1u8);", "type.constraint"),
        ("trait E {} trait H { i32 op+<E T>(self, T t) => 3; } type B { trait H {} } i32 f(B b) => b + 1u8;",
         "type.constraint"),
        ("trait E {} trait H { i32 op+<E T>(self, T t); } type B { trait H { i32 op+<E X>(self, X x) => 3; } } "
         "enum M for H { V(B) } i32 f(M m) => m + 1u8;", "type.constraint"),
        ("trait R<type U> {} type B<type U> { i32 op+<R<U> V>(self, V v) => 9; } "
         "type A { trait R<i32> {} } i32 f(B<u8> b, A a) => b + a;", "type.constraint"),
        ("trait R<type U> {} trait T<type U> { i32 op+<R<U> V>(self, V v) => 8; } "
         "type B { trait T<u8> {} } type A { trait R<i32> {} } i32 f(B b, A a) => b + a;", "type.constraint"),
        ("type T { i32 op+<type V>(self, V v) if V == i32 => 1; } i32 f(T t) => t + 1u8;", "type.declaration-condition"),

        (apply + "type T {} i32 g<type U>() => apply<U:missing>(); i32 main() => g<T>();", "resolve.type-member"),
        (apply + "type T { public bool f() => true; } i32 g<type U>() => apply<U:f>(); i32 main() => g<T>();",
         "type.mismatch"),

        ("trait E {} i32 useE<E U>(U u) => 1; trait D { i32 g(self) => useE(self); } "
         "type A { trait D {} trait E {} } type B { trait D {} }", "type.constraint"),
        ("trait E {} type W<E U> {} trait D { i32 f(self) { W<type(self)> a {}; return 0; } } type B { trait D {} }",
         "type.constraint"),
        ("trait E {} trait H<E U> {} trait D { i32 f(self) { if H<type(self)> in self { return 2; } return 0; } } "
         "type B { trait D {} }", "type.constraint"),
        ("trait E { i32 e(self) => 1; } trait D { E* g(self) => &self as E*; } "
         "type A { trait D {} trait E {} } type B { trait D {} }", "type.trait-cast"),
        ("trait E { void e(self!); } trait D { E!* g(self!) => &self! as E!*; } type B { trait D {} }", "type.trait-cast"),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "types", "--literal-code", code)
        actual = [kind for *_, kind in diagnostics(result)]
        check(actual == [expected], f"{code}: {actual} {result.stderr.decode()}")

    defaults = [
        ("i32 hid() => 1; trait S { i32 f(self, i32 a := hid()); } type B { trait S { i32 f(self, i32 x) => x; } } "
         "i32 main() { B t {}; return t.f(); }", "type.default-constant"),
        ("i32 n = 1; trait S { i32 f(self, i32* a := &n); } type B { trait S { i32 f(self, i32* x) => *x; } } "
         "i32 main() { B t {}; return t.f(); }", "type.default-address"),
        ("i32 g() => 2; trait S { i32 f(self, i32 n := g()); } type T { trait S { i32 f(self, i32 n) => n; } } "
         "i32 f(S* p) => p->f();", "type.default-constant"),
        ("i32 g() => 2; trait S { i32 f<type U>(self, U x, i32 n := g()); } "
         "type T { trait S { i32 f<type U>(self, U x, i32 n) => n; } } i32 f(T t) => t.f(1u8);", "type.default-constant"),
    ]
    for code, expected in defaults:
        for stage in ("types", "mir"):
            result = run(executable, "--emit", stage, "--literal-code", code)
            actual = [kind for *_, kind in diagnostics(result)]
            check(actual == [expected], f"{stage}: {code}: {actual} {result.stderr.decode()}")


def check_operator_paths(executable: Path) -> None:
    left = "trait N = u8 | u16; type A { i32 op+<N V>(self, V v) => 5; } "
    add = "i32 sum(A a, B b) => a + b;"
    generic = "type B { i32 op+<type V>(self, V v) => 1; } i32 f(B b) => "
    conversion = "type B { op i32(~self) => 5; } "
    cases = [
        (left + "type B {} " + add, "type.constraint"),
        (left + "type B { i32 op+(u32 v, self) => 6; } " + add, "type.constraint"),
        (left + "type B { i32 op+<N U>(U v, self) => 6; } " + add, "type.constraint"),
        ("type A { i32 op+<type V>(self, V v) if V == u8 => 5; } type B { i32 op+(A v, self) => 6; } " + add,
         "type.declaration-condition"),
        ("type B {} i32 f(B b) => b:op-(b);", "resolve.type-member"),
        ("type B {} i32 g<type T>(T b) => b:op-(b); i32 f() => g(B {});", "resolve.type-member"),
        ("type B { i32 op-(self) => 1; } i32 f(B* p) => p:op-(*p);", "resolve.type-member"),
        ("type B { i32 op-(self) => 1; } i32 f(B b) => b:op-<u8>(b);", "type.argument-count"),
        (generic + "B:op+<u8, u16>(b, 1);", "type.argument-count"),
        (generic + "B:op+<U := u8>(b, 1);", "type.argument-name"),
        (generic + "B:op+<u8>(b, 1u16);", "type.mismatch"),
        (generic + "b:op+(b, 1);", "type.deduction-missing"),
        ("trait E {} type B { i32 op+<E V>(self, V v) => 5; } i32 f(B b) => b:op+<u8>(b, 1);", "type.constraint"),
        ("type B { bool op<<type V>(self, V v) => true; } bool f(B b) => B:op<<u8>(b, 1u16);", "type.mismatch"),
        (conversion + "i32 main() { B b {}; return B:op i32(~b); }", "type.conversion-path"),
        (conversion + "i32 f(~B b) => b:op i32(~b);", "type.conversion-path"),
        (conversion + "void f() { auto g = B:op i32; }", "type.conversion-path"),
        ("trait S { op i32(~self); } type B { trait S { op i32(~self) => 5; } } "
         "i32 main() { B b {}; return (S in B):op i32(~b); }", "type.conversion-path"),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "mir", "--literal-code", code)
        actual = [kind for *_, kind in diagnostics(result)]
        check(actual == [expected], f"{code}: {actual} {result.stderr.decode()}")
        if expected == "type.conversion-path":
            check(b"help: Use `as`" in result.stderr, f"missing conversion suggestion: {result.stderr.decode()}")

    source = "type B { i32 op-(self) => 42; } B make() => B {}; i32 f(B b) => make():op-(b);"
    result = run(executable, "--emit", "mir", "--literal-code", source)
    check(result.returncode == 0 and result.stderr.count(b"warning[type.unevaluated-path]") == 1, result.stderr.decode())


def check_trait_operators(executable: Path, root: Path) -> None:
    library = write(root, "operators.aoo", "module ops; export trait Negate { i32 op-(self); } "
                    "export trait Negative = Negate; export type T { trait Negate { i32 op-(self) => 42; } }")
    caller = write(root, "visible.aoo", "import ops:T; import ops:Negative as N; i32 read(T t) => -t;")
    check(run(executable, "--emit", "types", library, caller).returncode == 0, "an imported trait alias should supply unary minus")
    source = ("import module ops; import ops:T; i32 read(T t) { { trait N = ops:Negate; "
              "trait Also = N; i32 inside = -t; } return -t; }")
    caller = write(root, "local.aoo", source)
    result = run(executable, "--emit", "types", caller, library)
    check([(col, code) for _, _, col, _, _, code in diagnostics(result)]
          == [(source.rindex("-t") + 1, "type.unary-operator")], result.stderr.decode())
    source = "type T { T op+(self, T other) => T {}; T op+(T other, self) => T {}; }"
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0 and result.stderr.count(b"warning[type.unused-right-operator]") == 1,
          result.stderr.decode())


def check_nominal_types(executable: Path, root: Path) -> None:
    left = write(root, "left.aoo", "module left; export type T {} export T id(T x) => x;")
    right = write(root, "right.aoo", "module right; export type T {}")
    exports = write(root, "exports.aoo", "module api; export left:{T, id};")
    source = "import api:{T as A, id}; import right:T as B; A good(A x) => id(x); A bad(B x) => id(x);"
    caller = write(root, "caller.aoo", source)
    for order in ((caller, left, right, exports), (exports, right, left, caller)):
        result = run(executable, "--emit", "types", *order)
        errors = [(p, c, code) for p, _, c, _, _, code in diagnostics(result)]
        check(errors == [(str(caller), source.rindex("x);") + 1, "type.mismatch")], result.stderr.decode())
        check(result.returncode == 1, "invalid call succeeded")
        names = run(executable, "--emit", "names", *order)
        check(names.returncode == 0, "an earlier dump entered the type checker")


def check_type_depth(executable: Path) -> None:
    depth = "type.instantiation-depth"
    record = "type B<type T> { public B<T*>* up; } "
    enum = "enum E<type T> { A(E<T*>*), N } "
    mutual = "type A<type T> { public C<T*>* next; } type C<type T> { public A<T>* back; } "
    cases: list[tuple[str, list[tuple[str, str]]]] = [
        (record, []),
        (record + "void use(B<u8> b) {}", [("up", depth)]),
        (record + "void use(B<u8>* b) {}", [("up", depth)]),
        (record.replace("* up", "[] up") + "void use(B<u8> b) {}", [("up", depth)]),
        (enum + "void use(E<u8> e) {}", [("A(", depth)]),
        (record.replace("T*>", "T>") + "void use(B<u8>* b) {}", []),
        (mutual + "void use(A<u8> a) {}", [("back", depth)]),
        ("import std:container:Array; void use(Array<Array<Array<u8>>> values) {}", []),
        (record + enum + "void use(B<u8> b, B<u16> other, E<u8> e) {} u8 wrong() => false;",
         [("up", depth), ("A(", depth), ("false", "type.mismatch")]),
        ("type Node { Node child; }", [("child", "type.recursive-layout")]),
        (record.replace("* up", " up") + "void use(B<u8> b) {}", [("<u8>", "type.layout-cycle")]),
        (enum.replace("*)", ")") + "void use(E<u8> e) {}", [("<u8>", "type.layout-cycle")]),
    ]
    for source, markers in cases:
        result = run(executable, "--instantiation-depth", "64", "--emit", "types", "--literal-code", source,
                     shipped_std=source.startswith("import"))
        actual = sorted((line, col, code) for _, line, col, _, _, code in diagnostics(result))
        expected = sorted((1, source.index(marker) + 1, code) for marker, code in markers)
        check(result.returncode == int(bool(expected)) and actual == expected, f"{source}: {result.stderr.decode()}")
        if source.startswith(mutual):
            # Count each declaration separately, even with twice as many links.
            dump = cast(Dump, records("types", result.stdout)[0])
            names = {item["spelling"] for item in dump["types"]}
            for name, first in (("A", 0), ("C", 1)):
                instances = {s for s in names if s.startswith(name + "<u8") and s.endswith(">")}
                check(instances == {f"{name}<u8{'*' * i}>" for i in range(first, first + 64)}, repr(instances))
            check(b"A<...>" in result.stderr and b"***" not in result.stderr, result.stderr.decode())


def check_instantiation_limits(executable: Path) -> None:
    option = "--instantiation-depth"
    help_text = run(executable, "--help").stdout.decode()
    row = " ".join(help_text.split(option, 1)[1].split("--no-wrappable-checks", 1)[0].split())
    check(row.startswith("N Maximum depth of nested instantiations.") and "(default: 256)" in row, help_text)
    for invalid in ("-1", "0", "1.5", "invalid", "18446744073709551616"):
        bad = run(executable, option, invalid, "--emit", "types", "--literal-code", "void f() {}")
        check(bad.returncode != 0 and option.encode() in bad.stderr, invalid)

    def verify(source: str, expected: str | None, *depths: int, stress: bool = False) -> str:
        flags = [part for depth in depths for part in (option, str(depth))]
        result = subprocess.run([executable, "--no-std", "--emit", "types", "--literal-code", source, *flags],
                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=240 if stress else 20)
        codes = [d[-1] for d in diagnostics(result)]
        message = result.stderr.decode()
        check(codes == ([expected] if expected else []) and result.returncode == int(bool(expected)),
              f"{source[:100]} {depths}: {message}")
        if expected == DEPTH and "stack space" not in message:
            check(option in message and str(depths[-1] if depths else 256) in message, message)
        return message

    for source in limited_cases().values():
        verify(source, None, 4)
        verify(source, DEPTH, 3)
    for source in evaluations(257).values():
        verify(source, DEPTH)
    verify(COUNTER + "u64 x = count<200>;", None)
    verify(COUNTER + "u64 x = count<300>;", DEPTH)
    verify(COUNTER + "u64 x = count<300>;", None, 2, 400)
    verify(COUNTER + "u64 x = count<300>;", DEPTH, 400, 2)
    for source, limit, code in stress_cases():
        message = verify(source, code, limit, stress=True)
        if source == INFINITE:
            check("stack space" in message and option not in message, message)
        if source == PAIR:
            check("Pair<...>" in message and len(message) < 400, message)
        if code == COUNT:
            check("65,536" in message, message)


def check_generic_instances(executable: Path, root: Path) -> None:
    operator = "T sum<type T>(T a, T b) => a + b;"
    use = "Point f(Point a) => sum(a, a);"
    result = run(executable, "--emit", "types", "--literal-code", f"type Point {{}}\n{operator}\n{use}")
    check([d[-1] for d in diagnostics(result)] == ["type.binary-operator", "type.instantiation"], result.stderr.decode())
    lines = result.stderr.decode().splitlines()
    check("Operator `+` is not defined for `Point` and `Point`." in lines[0] and lines[1] == "  In `sum<Point>`.", repr(lines))
    check(lines.count("2 | " + operator) == lines.count("3 | " + use) == 1, repr(lines))

    definition = "module lib; export T id<type T>(T x) { type A = T; A local = 7; return x; }"
    lib = write(root, "lib_generic.aoo", definition)
    api = write(root, "api_generic.aoo", "module api; export lib:id;")
    source = ("import api:id as f; import module lib; void calls() { "
              "u8 a = f<u8>(255); u16 b = lib:id<u16>(300); u8 c = f(1); u64 wide = f(1u8); }")
    user = write(root, "use_generic.aoo", source)
    for order in ((user, lib, api), (api, lib, user)):
        result = run(executable, "--emit", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        files = {f["file"]: f for f in (cast(Dump, row) for row in records("types", result.stdout))}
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
    arrays = write(root, "arrays.aoo", "module arrays; usize pad = 1; export T[N + pad] filled<type T, usize N>(T x) => [x; N + pad];")
    consumer = write(root, "array_uses.aoo", "import arrays:filled; usize pad = 9; void use() { "
                     "u8[3] a = filled<u8, 2>(7); u8[5] b = filled<u8, 4>(8); u8[3] c = filled<u8, 1 + 1>(9); }")
    for order in ((arrays, consumer), (consumer, arrays)):
        result = run(executable, "--emit", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        provider = next(f for f in (cast(Dump, row) for row in records("types", result.stdout)) if f["file"] == str(arrays))
        spellings = {entry["id"]: entry["spelling"] for entry in provider["types"]}
        signatures = [spellings[item["signature"]] for item in provider["instances"]]
        check(sorted(signatures) == ["[]u8[3](u8)", "[]u8[5](u8)"], "dependent bounds must use the declaration scope and canonical arguments")
    constants = write(root, "constants.aoo", "module constants; export u16 doubled<u16 N> = 2 * N;")
    exports = write(root, "exports.aoo", "module exports; export constants:doubled;")
    reads = write(root, "reads.aoo", "import exports:doubled as twice; u16 a = twice<1 + 2>; u16 b = twice<N := 3>; u16 c = twice<7>;")
    for order in ((reads, constants, exports), (exports, constants, reads)):
        result = run(executable, "--emit", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        files = {f["file"]: f for f in (cast(Dump, row) for row in records("types", result.stdout))}
        check(len(files[str(constants)]["instances"]) == 2, "equal constant arguments must reuse one instantiation")
        uses = {e.get("constantBits") for e in files[str(reads)]["expressions"] if e.get("builtin") == "comptime-value"}
        check(uses == {"0x6", "0xe"}, "constant imports must preserve their values in either file order")
    left = write(root, "left_payload.aoo", "module left; export type Payload {}")
    right = write(root, "right_payload.aoo", "module right; export type Payload {}")
    nominal = write(root, "nominal_calls.aoo", "import left:Payload as A; import right:Payload as B; "
                    "T id<type T>(T x) => x; void call(A a, B b) { id(a); id(b); }")
    result = run(executable, "--emit", "types", nominal, left, right)
    check(result.returncode == 0, result.stderr.decode())
    caller = next(f for f in (cast(Dump, row) for row in records("types", result.stdout)) if f["file"] == str(nominal))
    types = {entry["id"]: entry["spelling"] for entry in caller["types"]}
    check({types[item["arguments"][0]] for item in caller["instances"]} == {"left:Payload", "right:Payload"},
          "same-spelled nominal type arguments must keep their declaration identity")
    source = ("u8 take<u8 N>() => N; f64 value<f64 F>() => F; void calls() { "
              "take<1 + 2>(); take<N := 3>(); take<4>(); value<0.0>(); value<-0.0>(); }")
    result = run(executable, "--literal-code", source, "--emit", "types")
    check(result.returncode == 0, result.stderr.decode())
    dump = cast(Dump, records("types", result.stdout)[0])
    call_instances = {source[e["begin"]:e["end"]]: e["instance"] for e in dump["expressions"] if "instance" in e}
    check(len(dump["instances"]) == 4 and call_instances["take<1 + 2>()"] == call_instances["take<N := 3>()"]
          and call_instances["take<4>()"] != call_instances["take<N := 3>()"]
          and call_instances["value<0.0>()"] != call_instances["value<-0.0>()"],
          "computed scalar arguments must preserve their bit identity and reuse the matching instance")
    bad = write(root, "bad_generic.aoo", "import api:id; u8 bad = id<u8>(300);")
    result = run(executable, "--emit", "types", lib, api, bad)
    check([(p, c) for p, _, _, _, _, c in diagnostics(result)] == [(str(bad), "type.literal-range")],
          result.stderr.decode())


def check_comptime_conditions(executable: Path, root: Path) -> None:
    source = ("usize size<type T>(T x) { if T:type:is_array { return T:type:len; } else { return 1; } }"
              " void f(u8[2] x) { size(x); size(7u8); }")
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0, result.stderr.decode())
    dump = cast(Dump, records("types", result.stdout)[0])
    choices = [expr["compileTimeBranch"] for instance in dump["instances"] for expr in instance["expressions"]
               if "compileTimeBranch" in expr]
    check(sorted(choices) == [False, True], "each instance must record its own compile-time branch")

    fields = write(root, "ring_fields.aoo", "module rings; export type Ring<type T, usize N> if N > 0 { public T[N] items; }")
    methods = write(root, "ring_methods.aoo",
                    "module rings; export type Ring<type T, usize N> if T:type:size <= 4 { public usize length(self) => N; }")
    good = write(root, "ring_good.aoo", "import rings:Ring; usize f(Ring<u16, 3> r) => r.length();")
    bad = write(root, "ring_bad.aoo", "import rings:Ring; type Bad = Ring<u64, 1>;")
    for order in ((fields, methods), (methods, fields)):
        result = run(executable, "--emit", "mir", good, *order)
        check(result.returncode == 0, result.stderr.decode())
        result = run(executable, "--emit", "types", *order, bad)
        check([(path, code) for path, _, _, _, _, code in diagnostics(result)] == [(str(bad), "type.declaration-condition")]
              and b"T:type:size <= 4" in result.stderr and str(methods).encode() in result.stderr, result.stderr.decode())


def check_containers(executable: Path) -> None:
    source = """import std:container:{Array, String};
type Unique { public u8 n; dup = void; }
void check(Array<Unique>! a, Unique[] items, String text, Array<u8> bytes) {
    a.clone();
    a.append(items);
    dup a;
    dup text;
    bytes[0] = 1;
    u16[1] wide = [1];
    bool same = text == wide;
}
void frozen(Array<Unique> values) { values[0].n = 1; }"""
    result = run(executable, "--emit", "mir", "--literal-code", source, shipped_std=True)
    actual = sorted((line, code) for _, line, _, _, _, code in diagnostics(result))
    check(actual == [(4, "type.declaration-condition"), (5, "type.declaration-condition"),
                     (6, "own.disabled-dup"), (7, "own.disabled-dup"), (8, "own.immutable"),
                     (10, "type.declaration-condition"), (12, "own.immutable")], result.stderr.decode())
    empty = "import std:container:Array; type Empty {} void f() { auto a = Array<Empty>:new(); }"
    result = run(executable, "--emit", "types", "--literal-code", empty, shipped_std=True)
    check({row[-1] for row in diagnostics(result)} == {"type.pointer-size"}, result.stderr.decode())

    frozen = """import std:container:{Array, String};
type Entry { public i32 n; }
trait Up { i32 n; void up(self!); i32 read(self); }
trait Up in Entry {
    void up(self!) { self.n++; }
    i32 read(self) => self.n;
}
void frozen(Array<Entry> a, String s, u16[1] wide) {
    (Up in a[0]).up();
    (Up in a[0]).n = 1;
    (Up in a[0]).read();
    bool reverse = wide == s;
}"""
    result = run(executable, "--emit", "mir", "--literal-code", frozen, shipped_std=True)
    actual = sorted((line, code) for _, line, _, _, _, code in diagnostics(result))
    check(actual == [(9, "own.immutable"), (10, "own.immutable"), (12, "type.declaration-condition")], result.stderr.decode())


def check_variant_context(executable: Path) -> None:
    source = """import std:container:Array;
enum Tok { value(i32), last, removed }
enum Maybe<type T> { Some(T), None }
type Cell<type T> {
    public T item;
    public T take(self, T input) => dup input;
    public T bad(self) => removed;
    public void write(self!) { self.item = last; }
}
trait Missing<type T> {
    T get(self) => value(1);
}
type Holder { trait Missing<Tok> {} }
T pick<type T>(T a, T b) => dup a;
T bad<type T>(T input) {
    T a = value(3);
    T! b = last;
    b = removed;
    Cell<T>! x = {item = last};
    x.item = value(3);
    x.take(removed);
    pick<T>(last, input);
    pick(input, last);
    Array<T>! v = Array<T>:new();
    v.push(value(1));
    v[0] = removed;
    T[1]! r = [last];
    r[0] = value(1);
    Maybe<T> inner = Some(last);
    return if (true) last else input;
}
void test(Cell<Tok>! c, Holder h) {
    bad(Tok:last);
    c.bad();
    c.write();
    h.get();
}"""
    result = run(executable, "--emit", "types", "--literal-code", source, shipped_std=True)
    actual = sorted((line, code) for _, line, _, _, _, code in diagnostics(result))
    unknown = [7, 8, 11, *range(16, 24), *range(25, 31)]
    check(actual == [(line, "type.unknown-name") for line in unknown], result.stderr.decode())


def check_binding_patterns(executable: Path) -> None:
    def expect(source: str, lines: list[int], code: str = "type.unknown-name") -> None:
        result = run(executable, "--emit", "types", "--literal-code", source, shipped_std=True)
        actual = sorted((line, diagnostic) for _, line, _, _, _, diagnostic in diagnostics(result))
        check(actual == [(line, code) for line in lines], result.stderr.decode())

    expect("""enum Tok { value(i32), last, other }
enum Maybe<type T> { Some(T), None }
enum Result<type T> { Ok(T), else: Fail }
void check<type T>(~Maybe<T>! m, T!*? p, ~Result<T> r, ~Result<T> u, T[2]! s) {
    if T == Tok {
        match m! { Some(x) { x = last; } None {} };
        if (auto q = p) { *q = last; }
        auto ptr = p else return;
        *ptr = last;
        T v = r else last;
        T w = u else { break dup last; };
        for auto! x in s! { x = dup last; }
        auto! [a, b] = dup s;
        a = dup last;
        auto f = [] void (T! z) { z = dup last; };
        auto g = [] T (T z) => dup z;
        g(last);
        auto! h = [T! c = dup last] void () {};
        auto! inferred = Maybe:Some(dup s[0]);
        match inferred! { Some(x) { x = last; } None {} };
        auto edit = [] void (~T! z) { z = last; };
    }
}
void instantiate(Maybe<Tok> m, Tok!*? p, Result<Tok> r, Tok[2]! s) { check<Tok>(dup m, p, dup r, dup r, s!); }""", [6, 7, 9, 10, 11, 12, 14, 15, 17, 18, 20, 21])

    expect("""enum Tok { value(i32), last, other }
void probe<type T>(T(T) f, []T(T) g, T seed) {
    if T == Tok {
        f(last);
        g(last);
        auto! a = f(seed);
        auto! b = g(seed);
        a = last;
        b = last;
        auto! c = [T! x = dup seed] void () { x = last; };
        T(T) h = dup f;
        h(last);
        auto! d = h(seed);
        d = last;
    }
}
void check(Tok(Tok) f, []Tok(Tok) g, Tok seed) { probe<Tok>(f, g, seed); }""", [4, 5, 8, 9, 10, 12, 14])

    expect("""enum Tok { value(i32), last, other }
void unknown<type F>(F fn) {
    fn(last);
    auto! v = fn(Tok:last);
    v = last;
}
void check([]Tok(Tok) f) { unknown(f); }""", [3, 5])

    expect("""enum Tok { value(i32), last }
type Box<type T> {
    public T x;
    T op-(self) => dup self.x;
    T op+(self, i32 rhs) => dup self.x;
    T op+(i32 lhs, self) => dup self.x;
}
void mainCase<type T>(Box<T> b) {
    if T == Tok {
        auto! x = -b;
        x = last;
        auto! y = b + 1i32;
        y = last;
        auto! z = 1i32 + b;
        z = last;
        auto! q = Box<T>:op-(b);
        q = last;
        auto! r = Box<Tok>:op+(1i32, b);
        r = last;
    }
}
void test(Box<Tok> b) { mainCase<Tok>(b); }""", [11, 13, 15, 17])

    expect("""enum Tok { value(i32), last }
type Util { V op+<type V>(self, V other) => dup other; }
void probe<type T>(Util u, T seed) {
    if T == Tok {
        auto! x = u + seed;
        x = last;
        auto! y = Util:op+(u, seed);
        y = last;
        auto! z = Util:op+<Tok>(u, seed);
        z = last;
        auto! v = Util:op+<T>(u, seed);
        v = last;
    }
}
void test(Util u, Tok t) { probe(u,t); }""", [6, 8, 12])

    expect("""enum Tok { value(i32), End }
void take(~Tok t) {}
void f(Tok End) {
    take(End);
    take((End));
    Tok t = End;
}""", [4, 5, 6], "type.ambiguous-variant")


def check_callable_values(executable: Path) -> None:
    source = Path(__file__).resolve().parent / "run" / "callable_values.aoo"
    text = source.read_bytes()
    result = run(executable, "--emit", "types", source)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    dumps = [cast(Dump, row) for row in records("types", result.stdout)]
    dump = next(row for row in dumps if Path(row["file"]) == source)
    types = {item["id"]: item["spelling"] for item in dump["types"]}
    instances = {item["id"]: item for item in dump["instances"]}
    selected: dict[str, int] = {}
    for spelling, signature in ((b"f<i32>", "[]i32()"), (b"id", "[]i32(i32)"), (b"T:f<i32>", "[]i32()")):
        ids = {item["instance"] for item in dump["expressions"]
               if "instance" in item and text[item["begin"]:item["end"]] == spelling}
        check(len(ids) == 1, f"{spelling!r}: {ids}")
        instance = instances[next(iter(ids))]
        check(types[instance["signature"]] == signature, repr(instance))
        check([types[arg] for arg in instance["arguments"]] == ["i32"], repr(instance))
        selected[spelling.decode()] = instance["id"]
    check(len(set(selected.values())) == 3, repr(selected))

    for code, expected in (
        ("T f<type T>() => 42; void sample() { auto g = f; }", "type.deduction-missing"),
        ("T same<type T>(T x) => x; void sample() { []i32(u8) g = same; }", "type.deduction-conflict"),
        ("T f<type T>() if (T == u8) => 42; void sample() { []i32() g = f<i32>; }", "type.declaration-condition"),
        ("type B { i32 op-(self) => 1; i32 op-(self, i32 a) => a; } void sample() { auto g = B:op-; }",
         "type.qualified-operator"),
        ("i32 call<type T>([T]i32() f) => f(); i32 main() => call([i32 x = 42] i32 () => x);", "type.deduction-missing"),
        ("i32 call<type T>([T]i32() f) => f(); i32 main() => call<u8>([i32 x = 42] i32 () => x);", "type.mismatch"),
        ("type Q { [Q]void() cb; }", "type.recursive-layout"),
        ("type A<type T> { public [A<T>]i32() cb; } void probe(A<u8> q) {}", "type.recursive-layout"),
        ("type A<type T> { public [T]i32() cb; } type B { public A<B> cb; } void probe(B q) {}",
         "type.recursive-layout"),
        ("enum Choice { Value([i32]i32()), Empty } bool same(Choice a, Choice b) => a != b;", "type.comparison"),
        ("void sample() { auto a = [i32 x = 1] i32 () => x; auto b = dup a; bool same = a != b; }", "type.comparison"),
    ):
        rejected = run(executable, "--emit", "types", "--literal-code", code)
        check(rejected.returncode == 1 and [item[-1] for item in diagnostics(rejected)] == [expected],
              rejected.stderr.decode())
    for code in (
        "type Q { Q() cb; }",
        "type A<type T> { public T val; } void probe(A<[A<u8>]i32()> q) {}",
        "type A<type T> { public A<T>() cb; } void probe(A<u8> q) {}",
        "type Q { [Q[0]]void() cb; }",
    ):
        valid = run(executable, "--emit", "types", "--literal-code", code)
        check(valid.returncode == 0 and not valid.stderr, valid.stderr.decode())


def check_type_aliases(executable: Path) -> None:
    header = (
        "type Tuple<type A, type B> { public A first; public B second; }\n"
        "type Pair<type T> = Tuple<T, T>;\n"
        "type Same<type T> = Pair<T>;\n"
        "type Forward = Same;\n"
        "type Both = Tuple;\n"
        "type ID<type T> = T;\n"
        "type Callback<type T> = []T(T);\n"
        "type Bytes<usize N := 2> = u8[N];\n"
        "type More<usize N> = Bytes<N + 1>;\n"
        "T id<type T>(T x) => x;\n"
        "T first<type T>(Pair<T> pair) => pair.first;\n"
    )
    body = (
        "i32 main() {\n"
        "    Forward<ID<u8>> pair {first = 40, second = 2};\n"
        "    Both<u8, u16> mixed {first = 1, second = 2};\n"
        "    Callback<u8> callback = id;\n"
        "    Bytes two = [1, 2];\n"
        "    More<2> three = [1, 2, 3];\n"
        "    bool same = Pair<u8> == Tuple<u8, u8>;\n"
        "    bool generic = Both == Tuple;\n"
        "    return (callback(first(pair)) + mixed.first + two[0]) as i32;\n"
        "}"
    )
    expanded = (header + body).replace("first<type T>(Pair<T>", "first<type T>(Tuple<T, T>")
    for alias, target in (
        ("Forward<ID<u8>>", "Tuple<u8, u8>"), ("Both<u8, u16>", "Tuple<u8, u16>"),
        ("Callback<u8>", "[]u8(u8)"), ("Bytes two", "u8[2] two"), ("More<2>", "u8[3]"),
        ("Pair<u8> ==", "Tuple<u8, u8> =="), ("Both ==", "Tuple =="),
    ):
        expanded = expanded.replace(alias, target)
    fingerprints: list[dict[str, tuple[str, str | None]]] = []
    for source in (header + body, expanded):
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
        dump = cast(Dump, records("types", result.stdout)[0])
        types = {row["id"]: row["spelling"] for row in dump["types"]}
        expressions = {source[e["begin"]:e["end"]]: e for e in dump["expressions"]}
        fingerprints.append({text: (types[expressions[text]["type"]], expressions[text].get("constantBits"))
                             for text in ("first(pair)", "callback(first(pair))", "mixed.first", "two[0]")})
        comparisons = [e.get("constantBits") for e in dump["expressions"] if e.get("builtin") == "type-comparison"]
        check(comparisons == ["0x1", "0x1"], repr(comparisons))
        inst = {types[item["signature"]] for item in dump["instances"]}
        check(inst == {"[]u8(u8)", "[]u8(Tuple<u8, u8>)"}, repr(inst))
        mir = run(executable, "--emit", "mir", "--literal-code", source)
        functions = records("mir", mir.stdout)
        check(mir.returncode == 0 and not mir.stderr and functions and all(f["complete"] is True for f in functions),
              mir.stderr.decode())
        ir = run(executable, "--emit", "ir", "--literal-code", source)
        check(ir.returncode == 0 and not ir.stderr, ir.stderr.decode())
    check(fingerprints[0] == fingerprints[1] == {text: ("u8", bits) for text, bits in (
        ("first(pair)", None), ("callback(first(pair))", None), ("mixed.first", "0x1"), ("two[0]", "0x1"),
    )}, repr(fingerprints))

    for target, owner in (("type B = Box;", "Box<u16, u8>"),
                          ("type B<type T> = Box<T, T>;", "Box<u16, u16>")):
        parameters = "type T, type U" if target == "type B = Box;" else "type T"
        source = (
            f"type Box<type A, type C> {{ public A value; }} {target} "
            "trait Show { u16 show(self); } "
            f"trait Show in B<{parameters}> if T == u16 {{ u16 show(self) => self.value; }} "
            f"u16 read({owner} x) => x.show(); "
            f"bool known() => Show in {owner}; "
            "bool missing() => Show in Box<u8, u16>;"
        )
        result = run(executable, "--emit", "ir", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    layers = ["type Node<type A, type B> {} type L0<type T> = Node<T, T>;"]
    layers += [f"type L{i}<type T> = Node<L{i - 1}<T>, L{i - 1}<T>>;" for i in range(1, 28)]
    layers.append("bool run() => L27<u8> == L27<u8>;")
    graph = run(executable, "--emit", "types", "--literal-code", " ".join(layers))
    check(graph.returncode == 0 and not graph.stderr, graph.stderr.decode())
    dump = cast(Dump, records("types", graph.stdout)[0])
    check([e.get("constantBits") for e in dump["expressions"] if e.get("builtin") == "type-comparison"] == ["0x1"],
          "repeated aliases lost the same expanded identity")

    recovery = "u8 recovered() => false;"
    for source, expected in (
        (header + "void bad(Tuple<u8, u16> pair) { first(pair); }", "type.deduction-conflict"),
        (header + "void bad(Pair<u8, u16> extra) {}", "type.argument-count"),
        (header + "type Fixed = Tuple<u8, u8>; void bad(Fixed<u8> extra) {}", "type.argument-count"),
        ("type ID<type T> = T; void bad(ID<42> x) {}", "type.argument-type"),
        ("type ID<type T> = T; void bad(ID x) {}", "type.deduction-missing"),
        (header + "type Underflow<usize N> = Bytes<N - 2>; void bad(Underflow<1> x) {}", "type.integer-operation"),
        (header + "type Invalid<usize N> = Bytes<N + true>; void bad(Invalid<1> x) {}", "type.binary-operator"),
        ("type Mut<type T> = T!; void bad(Mut<u8> x) { x = 4; }", "own.immutable"),
        ("type ID<type T> = T; void bad(ID<u8!> x) { x = 4; }", "own.immutable"),
        ("trait Two {} type Checked<Two T> = T; void bad(Checked<u8> x) {}", "type.constraint"),
        ("trait Two {} type Checked<Two T> = T; type Alias<type T> = Checked<T>; void bad(Alias<u8> x) {}", "type.constraint"),
        ("trait Two {} type Checked<Two T> = T; T id<type T>(Checked<T> x) => x; u8 bad() => id(1u8);",
         "type.constraint"),
        ("trait Two {} type Checked<Two T> = T; type Box<type T> { Checked<T> x; } void bad(Box<u8> x) {}",
         "type.constraint"),
        ("trait Two {} type Checked<Two T> = T; enum Box<type T> { Value(Checked<T>) } void bad(Box<u8> x) {}",
         "type.constraint"),
        ("trait Two {} type Mut<type T> = T!; trait Two in Mut<u8> {}", "type.trait-mutable-target"),
        ("type Bad<type T> = []void(~T!); void bad(Bad<u8> x) {}", "type.callable-transfer-mutability"),
        ("type Mut<type T> = T!; type Bad<type T> = []void(~Mut<T>); void bad(Bad<u8> x) {}",
         "type.callable-transfer-mutability"),
        ("type Loop<type T> = Loop<T>; void bad(Loop<u8> x) {}", "type.declaration-cycle"),
        ("type A<type T> = B<T>; type B<type T> = A<T>; void bad(A<u8> x) {}", "type.declaration-cycle"),
        ("type Loop<type T> = Loop<T*>; void bad(Loop<u8> x) {}", "type.declaration-cycle"),
        ("type Loop<usize N> = Loop<N + 1>;", "type.declaration-cycle"),
        ("type A<type T> = B<T>; type B<type T> = C<T>; type C<type T> = T; void bad(A<u8> x) {}", DEPTH),
    ):
        flags = ["--instantiation-depth", "2"] if expected == DEPTH else []
        stage = "mir" if expected == "own.immutable" else "types"
        result = run(executable, *flags, "--emit", stage, "--literal-code", source + "\n" + recovery)
        check(result.returncode == 1 and sorted(d[-1] for d in diagnostics(result)) == sorted([expected, "type.mismatch"]),
              f"{source}: {result.stderr.decode()}")



def check_redundant_casts(executable: Path) -> None:
    code = '''
type Id<type T> = T;
T identity<type T>(T value) => value;
type Cell<type T> {
public:
    T value;
    void test(self) {
        u16 a = self.value as u16;
        T b = self.value as T; // redundant
    }
}
void convert<type T, type U>(T value, U other, u16 n) {
    u16 a = value as u16;
    T b = value as T; // redundant
    T c = n as T;
    u16 d = n as u16; // redundant
    T e = other as T;
    Id<T> f = value as Id<T>; // redundant
    u16 g = value as Id<u16>;
    auto saved = value;
    T h = saved as T; // redundant
    u16 i = saved as u16;
    T j = identity(value) as T; // redundant
    u16 k = identity(value) as u16;
    T l = identity(n) as T;
    u16 m = identity(n) as u16; // redundant
    T o = value as auto; // redundant
    u16 p = value as auto;
    T q = value as type(value); // redundant
    u16 r = value as type(n);
    T s = (if (true) value else value) as T; // redundant
    u16 t = (if (true) value else value) as u16;
    auto sum = value + value;
    u16 u = sum as u16;
    T v = (value + value) as T;
    u16 w = (n + n) as u16; // redundant
    u16 literal = 1 as u16;
}
void negation<type T>(T x, i32 n) {
    i32 a = (-x) as i32;
    i32 b = (-n) as i32; // redundant
}
void lengths<usize N, usize M>(u8[N] value) {
    u8[3] a = value as u8[3];
    u8[M] b = value as u8[M];
    u8[N] c = value as u8[N]; // redundant
}
void pointers<type T>(T!* p) {
    T* a = p as T*;
    T!* b = p as T!*; // redundant
}
type Concrete {
public:
    u16 value;
    u16 get(self) => self.value;
    u16 op+(self, u16 n) => n;
}
void inferred_member<type T>(T value, u16 n) {
    u16 field = value.value as u16;
    u16 method = value.get() as u16;
    u16 arithmetic = (value + n) as u16;
}
void slice_ptr<type T>(T[] source) {
    auto p = source.ptr();
    void* erased = p as void*;
    T* same = p as T*; // redundant
}
void test(u16 n, i32 signed, u8[3] bytes, void* ptr, Cell<u16> c, Concrete d, void[] slice) {
    convert<u16, u16>(n, n, n);
    negation(signed, signed);
    lengths<3, 3>(bytes);
    pointers<void>(ptr);
    c.test();
    inferred_member(d, n);
    slice_ptr(slice);
}
'''
    result = run(executable, "--no-std", "--literal-code", code, "--emit", "types")
    check(result.returncode == 0, result.stderr.decode())
    expected = [row for row, line in enumerate(code.splitlines(), 1) if line.endswith("// redundant")]
    actual = [int(match[2]) for match, _ in diagnostic_messages(result)
              if match[6] == "warning" and match[7] == "type.redundant-cast"]
    check(sorted(actual) == expected, f"Expected redundant casts on {expected!r}, got {actual!r}: {result.stderr.decode()}")

    calls = "import std:mem:free; void check(void* p, u16!* q) { free<void>(p); free<u16>(q); }"
    result = run(executable, "--literal-code", calls, "--emit", "types", shipped_std=True)
    check(result.returncode == 0 and "type.redundant-cast" not in result.stderr.decode(), result.stderr.decode())


def check_control_flow(executable: Path) -> None:
    never, dead = "flow.never-returns", "flow.unreachable"

    def verify(source: str, *warnings: str) -> None:
        output = run(executable, "--emit", "types", "--literal-code", source)
        actual = [(m[6], m[7]) for m, _ in diagnostic_messages(output)]
        check(output.returncode == 0 and actual == [("warning", w) for w in warnings], output.stderr.decode() or source)

    stop = "^ stop() { for {} } "
    verify("i32 a() { for {} }", never)
    verify("void a() { for (; true; ) {} }", never)
    verify("type C { public u8 a(self) { for {} } }", never)
    verify("i32 main() { for {} }")
    verify("i32 a(bool b) { if b { return 1; } else for {} }")
    verify("void a(bool b) { if b { for {} } }")
    verify("void a(bool b) { for { if b { break; } } }")
    verify("void a(u8*? p) { u8* q = p else return; for {} }")
    verify("void a() { auto fn = []u8() { return 1; }; for {} }", never)
    verify("i32 a() { if 1 == 3 { return 1; } else for {} }", never, dead)
    verify("i32 a() { if false { missing(); } else if true { return 1; } else { missing(); } }", dead, dead)
    verify("u8 a() => if (true) 1 else missing();", dead)
    verify("i32 a() { for { if false { break; } } }", never, dead)
    verify(stop + "void a() { stop(); }", never)
    verify(stop + "i32 a() => stop();", never)
    verify(stop + "i32 a() { return stop(); }", never)
    verify(stop + "i32 a(bool b) => if (b) stop() else 1;")
    for calls in ("", "g(1u8);", "g(1u16);", "g(1u8); g(1u16);"):
        caller = f" void use() {{ {calls} }}"
        verify("u8 g<type T>(T x) { for (; T == u8; ) {} return 2; }" + caller)
        verify("void g<type T>(T x) { for { if T == u8 { break; } } return; }" + caller)
        verify("u8 g<type T>(T x) { for { for { break; } } }" + caller, never)
        verify("u8 g<type T>(T x) { 'outer: for { for { break 'outer; } } return 1; }" + caller)
        verify("u8 g<type T>(T x) { if T == u8 { for {} } else for {} }" + caller, never)
        verify("u8 g<type T>(T x) { if 1 == 3 { return 1; } else for {} }" + caller, dead, never)
        verify("u8 g<type T>(T x) { if T == u8 { return 1; } else for {} }" + caller)
        verify(stop + "void g<type T>(T x) { stop(); }" + caller, never)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    executable = parser.parse_args(namespace=Options()).executable.resolve()
    check_control_flow(executable)
    check_builtin_primitives(executable)
    check_comptime_value_spelling(executable)
    check_parameter_packs(executable)
    check_pack_calls(executable)
    check_cases(executable)
    check_type_depth(executable)
    check_instantiation_limits(executable)
    check_containers(executable)
    check_variant_context(executable)
    check_binding_patterns(executable)
    check_lambda_comptime(executable)
    check_callable_values(executable)
    check_type_aliases(executable)
    check_defaults(executable)
    check_audited_examples(executable)
    check_lowering_inputs(executable)
    check_void_types(executable)
    check_redundant_casts(executable)
    check_string_slice_lengths(executable)
    check_exact_values(executable)
    check_operator_paths(executable)
    check_numeric_corpus(executable)
    check_c_arguments(executable)
    with TemporaryDirectory(dir=executable.parent) as temporary:
        root = Path(temporary)
        check_c_keyword_types(executable, root)
        check_nominal_types(executable, root)
        check_trait_operators(executable, root)
        check_traits(executable, root)
        check_trait_rules(executable, root)
        check_trait_path_calls(executable)
        check_contextual_operators(executable)
        check_operator_operand_diagnostics(executable)
        check_builtin_operator_lookup(executable)
        check_nested_operators(executable)
        check_nested_contextual_operators(executable)
        check_contextual_comparisons(executable)
        check_missing_operand_context(executable)
        check_nested_comparisons_and_lambdas(executable)
        check_trait_instances(executable, root)
        check_trait_specialization(executable)
        check_generic_instances(executable, root)
        check_comptime_conditions(executable, root)
        lib = write(root, "lib.aoo", "module lib; export type Byte = u8; export Byte id(Byte x) => x;")
        provider = write(root, "global.aoo", "module data; export auto n = 255u8;")
        consumer = write(root, "consumer.aoo", "import data:n; auto m = n; u8 read() => m;")
        for order in ((provider, consumer), (consumer, provider)):
            result = run(executable, "--emit", "types", *order)
            check(result.returncode == 0, result.stderr.decode())
            file = next(f for f in (cast(Dump, row) for row in records("types", result.stdout))
                        if f["file"] == str(consumer))
            types = {entry["id"]: entry["spelling"] for entry in file["types"]}
            check(all(types[e["type"]] == "u8" for e in file["expressions"]), "cross-file auto lost its type")
        for number in (255, 300):
            source = f"import lib:id; u8 use() => id({number});"
            user = write(root, "user.aoo", source)
            for order in ((user, lib), (lib, user)):
                result = run(executable, "--emit", "types", *order)
                errors = diagnostics(result)
                expected = [] if number == 255 else [(str(user), source.index("300") + 1, "type.literal-range")]
                check([(p, c, code) for p, _, c, _, _, code in errors] == expected, result.stderr.decode())
                files = [cast(Dump, row) for row in records("types", result.stdout)]
                file = next(f for f in files if f["file"] == str(user))
                if number == 255:
                    types = {entry["id"]: entry["spelling"] for entry in file["types"]}
                    typed = {source[e["begin"]:e["end"]]: types[e["type"]] for e in file["expressions"]}
                    check(typed["255"] == typed["id(255)"] == "u8", "alias or expected type lost")
    print("Type checker and dump probes passed.")


if __name__ == "__main__":
    main()