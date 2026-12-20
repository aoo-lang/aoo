"""Check dependent type substitution and completed runtime checks."""

from pathlib import Path

from stage_schema import records
from test_frontend import check, diagnostic_messages, run


def check_dependent_types(executable: Path, root: Path) -> None:
    dependent = "type Elem<type U> = U:type:ElementType; "
    factory = "type A { public u8 make() => 1; } type Other {} "
    forward = "void f<type T>(T x, type(x) y) {} "
    cases = (
        (dependent + "void put<type T>(Elem<T> x, T a) {} void swap<type T>(T a, Elem<T> x) {} "
         "T:type:ElementType first<type T>(T a) => a[0]; "
         "void test() { u8[2] a = [1, 2]; put(1u8, a); swap(a, 1u8); u8 v = first(a); "
         "[]u8(u8[2]) read = first<u8[2]>; }", ()),
        (dependent + "void f<type T>(Elem<Elem<T>> x, T data) {} "
         "void test() { u8[2][2] a = [[1, 2], [3, 4]]; f(1u8, a); }", ()),
        (dependent + "type Pair<type T, type U> [public T x; public U y;] "
         "void f<type T>(Pair<T, Elem<T>> x) {} void test(Pair<u8[2], u8> pair) { f(pair); }", ()),
        (dependent + "void f<type T>(Elem<T> x, T data) {} void test() { u8[2] a = [1, 2]; f(false, a); }",
         ("type.mismatch",)),
        ("void f<type T>(T[2]:type:ElementType x) {} void test() { f(1u8); }", ("type.deduction-missing",)),
        ("void f<type T := bool>(T[2]:type:ElementType x) {} void test() { f(1u8); }", ("type.mismatch",)),
        (factory + "void f<type T>(type(T:make()) x) {} void test() { f<A>(1); }", ()),
        (factory + "void f<type T>(type(T:make()) x) {} void test() { f<Other>(missing); }",
         ("resolve.type-member", "type.unknown-name")),
        (factory + "void f<type T>(type(T:make()) x) {} void test() { f(1u8); }", ("type.deduction-missing",)),
        ("void f<type T>() if false {} void test() { f<u8>(); }", ("type.declaration-condition",)),
        ("void f(u8 x, type(x) y) {} void test() { f(1u8, 2); }", ()),
        ("void f(u8 x, type(x) y) {} void test() { f(1u8, false); }", ("type.mismatch",)),
        (forward + "void test() { f(1u8, 2); f(true, false); }", ()),
        (forward + "void test() { f<u8>(1u8, false); }", ("type.mismatch",)),
        (forward + "void test() { f(1, 2u8); }", ("type.deduction-missing",)),
        ("void f<type T>(T:Missing x, T data) {} void test() { f(1u8, 2u8); }", ("resolve.type-member",)),
        ("type A { public u8 make() => 1; } type B { public bool make() => false; } "
         "void f<type T>(type(T:make()) x) {} void test() { f<A>(1); f<B>(false); f<A>(2); }", ()),
        ("type Invalid = i32:type:ElementType;", ("type.array-reflection",)),
        ("trait A {} type Invalid = A*:type:ElementType;", ("type.array-reflection",)),
    )
    for source, expected in cases:
        result = run(executable, "--emit", "types", "--literal-code", source)
        actual = [match[7] for match, _ in diagnostic_messages(result) if match[6] == "error"]
        check(result.returncode == int(bool(expected)) and sorted(actual) == sorted(expected),
              f"{source}\n{result.stderr.decode()}")
        if not expected:
            mir = run(executable, "--emit", "mir", "--literal-code", source)
            check(mir.returncode == 0 and all(body["complete"] for body in records("mir", mir.stdout)), mir.stderr.decode())
            ir = run(executable, "--emit", "ir", "--literal-code", source)
            check(ir.returncode == 0 and ir.stdout, ir.stderr.decode())

    library = root / "inner.aoo"
    bridge = root / "outer.aoo"
    main = root / "main.aoo"
    library.write_text("module inner; export type Elem<type U> = U:type:ElementType; "
                       "export type Output<type U> = type(U:make());", encoding="utf-8")
    bridge.write_text("module outer; import inner:{Elem, Output}; export type Base<type V> = Elem<Elem<V>>; "
                      "export type Result<type V> = Output<V>;", encoding="utf-8")
    main.write_text("import outer:{Base, Result}; type Factory { public u16 make() => 1; } "
                    "void f<type T>(Base<T> n, T data) {} void accept<type T>(Result<T> value) {} "
                    "i32 main() { u8[2][2] a = [[1, 2], [3, 4]]; f(1u8, a); accept<Factory>(2u16); return 0; }", encoding="utf-8")
    for inputs in ((main, bridge, library), (library, bridge, main)):
        result = run(executable, "--emit", "ir", *inputs)
        check(result.returncode == 0 and result.stdout, result.stderr.decode())


def check_reflection_type_completion(executable: Path) -> None:
    source = """type Array = u8[2]!;
type Slice = u8![];
type Pointer = u8!*?;
type Digits = u8..u8;
type Both = u16..=u16;
type Record { public u8 x; public u32 y; }
type Field = Record:y:Type;
usize offset = Record:y:offset;
bool fieldType = Field == u32;
bool named = u8:type:is_named;
bool anonymous = !Pointer:type:is_named;
bool arrayElement = Array:type:ElementType == u8;
bool sliceElement = Slice:type:ElementType == u8!;
bool pointerElement = Pointer:type:ElementType == u8!;
bool lower = Digits:type:ElementType == u8;
bool inclusive = Both:type:ElementType == u16;
bool outer = Array:type:is_mutable;
bool inner = Slice:type:ElementType:type:is_mutable;
bool immutableSlice = !Slice:type:is_mutable;
bool immutableByte = !u8:type:is_mutable;
i32 main() { return 0; }"""
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    row, = records("types", result.stdout)
    values = {source[item["begin"]:item["end"]]: item.get("constantBits") for item in row["expressions"]}
    for expression in ("u8:type:is_named", "!Pointer:type:is_named", "Array:type:ElementType == u8",
                       "Slice:type:ElementType == u8!", "Pointer:type:ElementType == u8!", "Digits:type:ElementType == u8",
                       "Both:type:ElementType == u16", "Array:type:is_mutable", "Slice:type:ElementType:type:is_mutable",
                       "!Slice:type:is_mutable", "!u8:type:is_mutable", "Field == u32"):
        check(values.get(expression) == "0x1", repr((expression, values.get(expression))))
    check(values.get("Record:y:offset") == "0x4", repr(values.get("Record:y:offset")))
    for stage in ("mir", "ir"):
        emitted = run(executable, "--emit", stage, "--literal-code", source)
        check(emitted.returncode == 0 and emitted.stdout, emitted.stderr.decode())