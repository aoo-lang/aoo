from pathlib import Path
from typing import cast

from stage_schema import records
from test_frontend import check, diagnostics, run, ROOT

from .dump import Dump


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
        ("usize g = 2; ", "usize*", "&g", None),
        ("", "u8[]", '"abc"', None),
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
    verify("usize g = 1; type P { public usize* v; } void f(P p := P {v = &g}) {}")
    verify('void f(u8* text := c"abc" + 1) {}', "type.address-constant", 'c"abc"')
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


def check_callable_values(executable: Path) -> None:
    source = ROOT / "tools" / "run" / "callable_values.aoo"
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