from pathlib import Path
from typing import cast

from instantiation_cases import DEPTH
from stage_schema import records
from test_frontend import check, diagnostics, run

from .dump import Dump


def check_dependent_value_arguments(executable: Path) -> None:
    aliases = """type Bytes<usize M> = u8[M];
type More<usize N> = Bytes<N + 1>;
type Twice<usize K> = More<K * 2>;
"""
    for pattern, lengths in (("More<N>", (3, 5)), ("Bytes<N + 1>", (3, 5)), ("Twice<N>", (5, 9))):
        a, b = lengths
        source = aliases + f"""
{pattern} use<usize N>({pattern} buffer) => buffer;
i32 main() {{
    use<2>([0; {a}]);
    use<4>([0; {b}]);
    return 0;
}}
"""
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
        dump = cast(Dump, records("types", result.stdout)[0])
        names = {row["id"]: row["spelling"] for row in dump["types"]}
        signatures = [names[item["signature"]] for item in dump["instances"]]
        check(sorted(signatures) == sorted(f"[]u8[{n}](u8[{n}])" for n in lengths), repr((pattern, signatures)))
        ir = run(executable, "--emit", "ir", "--literal-code", source)
        check(ir.returncode == 0 and ir.stdout and not ir.stderr, ir.stderr.decode())

    header = aliases + """type Box<usize M> { public u8 x; }
type Next<usize N> = Box<N + 1>;
void use<usize N>(More<N> buffer) {}
void accept<usize N>(Box<N + 1> item, u8[N] data) {}
void take<usize N>(Next<N> item) {}
"""
    source = header + """i32 main() {
    Box<3> item {x = 1};
    u8[2] data = [1, 2];
    accept(item, data);
    take<2>(item);
    []void(u8[3]) callback = use<2>;
    callback([0; 3]);
    return 0;
}"""
    result = run(executable, "--emit", "ir", "--literal-code", source)
    check(result.returncode == 0 and result.stdout and not result.stderr, result.stderr.decode())
    for call, expected in (
        ("use<2>()", "type.argument-count"),
        ("use<2>([0; 9])", "type.initializer-count"),
        ("use(u8[3] [0; 3])", "type.deduction-missing"),
        ("take<2>(Box<4> {x = 1})", "type.mismatch"),
        ("take(Box<3> {x = 1})", "type.deduction-missing"),
        ("accept(Box<4> {x = 1}, u8[2] [0; 2])", "type.mismatch"),
        ("use<18446744073709551615>([0; 1])", "type.integer-operation"),
    ):
        result = run(executable, "--emit", "types", "--literal-code", header + f"void bad() {{ {call}; }}")
        check([d[-1] for d in diagnostics(result)] == [expected], f"{call}: {result.stderr.decode()}")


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