from pathlib import Path
from typing import cast

from stage_schema import records
from test_frontend import check, diagnostic_messages, diagnostics, run, ROOT

from .dump import Dump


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

    for params, args, display, index in (
        ("type... Left, u8 A, type... Middle, bool B, type... Right", "A := 99, B := true", "99u8, true", "A as usize"),
        ("type... Ts", "", "", "Ts:len + 1"),
    ):
        text = f"void broken<{params}>() {{ u8[1] items = [0]; items[{index}]; }} void call() {{ broken<{args}>(); }}"
        result = run(executable, "--emit", "types", "--literal-code", text)
        check(any(f"In `broken<{display}>`." in message for _, message in diagnostic_messages(result)), result.stderr.decode())


def check_string_slice_lengths(executable: Path) -> None:
    source = 'u8[] a = "😀"; u16[] b = "😀"; u32[] c = "😀"; u8[] d = ""; auto e = "abc"; u8[3] f = "abc";'
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(not diagnostics(result), result.stderr.decode())
    file = cast(Dump, records("types", result.stdout)[0])
    types = {entry["id"]: entry["spelling"] for entry in file["types"]}
    raw = source.encode("utf-8")
    lengths = [(types[e["type"]], e.get("stringSliceLength")) for e in file["expressions"]
               if raw[e["begin"]:e["end"]].startswith(b'"')]
    check(lengths == [("u8[]", 4), ("u16[]", 2), ("u32[]", 1), ("u8[]", 0), ("u8[]", 3), ("u8[3]", None)], str(lengths))


def check_known_string_slices(executable: Path) -> None:
    mixed = ('u8 uart = 0; type Ref { public u8* target; public u8[] text; } '
             'Ref value = {target = &uart, text = "a"};')
    for source in (
        mixed + ' #error_if(value.text != "a");',
        'u8 f(u8[3] bytes) => bytes[..2][3];',
        'bool same = "" == [] && [] == "";',
        'bool same = u8[1] [97] == "a";',
    ):
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(result.returncode == 0, (source, result.stderr.decode()))

    for source, code in (
        ('void f(bool c, u8[3] bytes) { auto result = if (c) "yes" else bytes; }', "type.branch-value"),
        ('void f() { "ab"[2]; }', "type.index-bounds"),
        ('void f() { "ab"[..3]; }', "type.slice-range"),
        ('void f() { u8[] s = "ab"; s[2]; }', "type.index-bounds"),
        ('void f() { u8[] e = []; e[0]; }', "type.index-bounds"),
        ('void f(usize end) { u8[] s = "ab"; s[3..end]; }', "type.slice-range"),
        ('void f() { u8[] s = "a"; if (s.len() < 3) return; s[2]; }', "type.index-bounds"),
        ('u8 g = 0; bool same = &g == &g;', "type.address-constant"),
        ('bool same = c"a" == c"a";', "type.address-constant"),
        ('u8 g = 0; usize converted = &g as usize;', "type.address-constant"),
        ('usize converted = c"a" as usize;', "type.address-constant"),
        ('u8 g = 0; u8 value = if (&g == &g) 1 else 2;', "type.global-initializer"),
        ('u8 value = if (c"a" == c"a") 1 else 2;', "type.global-initializer"),
        (mixed + ' bool same = value.target == &uart;', "type.address-constant"),
        ('void f() { u8[]! s = "a"; type Wrong = u8[s.len()]; }', "type.array-length"),
        ('void f() { u8[] s = "a"; u8[]* address = &s; type Wrong = u8[s.len()]; }', "type.array-length"),
        ('void f() { u8[] s = "a"; type Wrong = u8[s[..].len()]; }', "type.array-length"),
        ('type Wrong<u8[] Text> {}', "type.comptime-parameter"),
    ):
        result = run(executable, "--emit", "types", "--literal-code", source)
        codes = {issue[-1] for issue in diagnostics(result)}
        check(result.returncode == 1 and code in codes, (source, code, result.stderr.decode()))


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
    path = ROOT / "tests" / "lexical" / "numeric_literals.aoo"
    result = run(executable, "--emit", "types", path)
    actual = {line for _, line, _, _, _, code in diagnostics(result) if code.startswith(("lex.", "parse.", "type."))}
    expected = {line for line, source in enumerate(path.read_text(encoding="utf-8").splitlines(), 1) if "// Error:" in source}
    check(actual == expected, f"{path.name}: missing {expected - actual}, unexpected {actual - expected}")