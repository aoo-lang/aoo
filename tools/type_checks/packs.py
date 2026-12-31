from pathlib import Path
import re
from typing import cast

from stage_schema import records
from test_frontend import check, diagnostics, run, ROOT

from .dump import Dump


def check_alias_pack_distribution(executable: Path) -> None:
    declaration = (ROOT / "tools/run/alias_pack_deduction.aoo").read_text(encoding="utf-8").split("i32 main()", 1)[0]
    for call in ("Lead:of()", "Row<u8>:of()", "Tail:of()"):
        source = declaration + f"void exercise() {{ auto result = {call}; }}"
        result = run(executable, "--emit", "types", "--literal-code", source)
        check([row[-1] for row in diagnostics(result)] == ["type.argument-distribution"], result.stderr.decode())
    nested = (ROOT / "tools/run/nested_pack_aliases.aoo").read_text(encoding="utf-8")
    result = run(executable, "--emit", "mir", "--literal-code", nested)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    mapped = ("type Row<type... Ts> {} type Pointers<type... Ts> = Row<u8, ...Ts*>; "
              "type More<type... Us> = Pointers<u16, ...Us>; "
              'void probe() { #error_if(More<u32> != Row<u8, u16*, u32*>, "Wrong mapped types."); }')
    result = run(executable, "--emit", "mir", "--literal-code", mapped)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    for suffix, code in (
        ("void probe() { auto missing = Front:of(1); }", "type.argument-distribution"),
        ("type Bad<type... Us> = Row<Us>;", "type.bare-pack"),
    ):
        result = run(executable, "--emit", "types", "--literal-code", nested.split("i32 main()", 1)[0] + suffix)
        check([row[-1] for row in diagnostics(result)].count(code) == 1, result.stderr.decode())

    defaulted = declaration.replace("of(Ts... values)", "of(Ts... values := 1u8; 2u16)")
    source = defaulted + "void exercise() { auto one = Lead:of(); auto two = Lead:of(auto); auto three = Lead:of(values := auto); }"
    result = run(executable, "--emit", "mir", "--literal-code", source)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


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
        ("void f<type T>(T*... a, T!*... b) {}", ["type.pack-adjacent"]),
        ("void f<type T, type U>(T*... a, U*... b) {}", ["type.pack-adjacent"]),
        ("void f<type T, usize N, usize M>(T[N]... a, T[M]... b) {}", ["type.pack-adjacent"]),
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

    source = ROOT / "tools" / "run" / "pack_call_distribution.aoo"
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
    check_element_pack_calls(executable)
    check_signature_expansions(executable)
    check_reviewed_pack_signatures(executable)
    check_separate_pack_parameters(executable)
    check_indexed_comptime_packs(executable)
    check_pack_instantiation_diagnostics(executable)


def check_element_pack_calls(executable: Path) -> None:
    base = """\
enum Maybe<type T> { Some(T), None }
type Tuple<type... Ts> [public Ts... items;]
type Entry<type K, type V> { public K key; public V value; }
usize count<type... Ts>(Maybe<Ts>... values) => Ts:len;
usize entries<type... Ks, type... Vs>(Entry<Ks, Vs>... values) => Ks:len + Vs:len;
"""
    signature = "void exercise(Maybe<u8> a, Maybe<u16> b, Entry<u8, bool> x, Entry<u16, u32> y, bool stopNow, u8* pointer)"
    positive = (
        ("", "count(a, b);", ("u8", "u16")),
        ("", "count<u8, u16>(a, None);", ("u8", "u16")),
        ("", "count(values := a; b);", ("u8", "u16")),
        ("", "count();", ()),
        ("", "entries<Ks := u8; u16>(x, y);", ("u8", "u16", "bool", "u32")),
        ("", "auto g = count<u8, u16>; g(a, b);", ("u8", "u16")),
        ("", "[]usize(Maybe<u8>, Maybe<u16>) g = count; g(a, b);", ("u8", "u16")),
        ("type Row<type... Ts> { public usize of(Maybe<Ts>... values) => Ts:len; } "
         "type Lead<type... Us> = Row<u8, ...Us>;", "Lead:of(a, b); Row<u8, u16>:of(a, b);", ("u8", "u16")),
        ("Tuple<...Ts> make<type... Ts>(Ts... values) => [...values];",
         "Tuple<u8, u16> result = make(1, 2);", ("u8", "u16")),
        ("Tuple<...Ts> make<type... Ts>(Maybe<Ts>... values) => [...(0 as Ts)];",
         "Tuple<u8, u16> result = make(None, None);", ("u8", "u16")),
        ("usize defaults<type... Ts := u8; u16>(Maybe<Ts>... values := None; None) => Ts:len;",
         "defaults(); defaults(values := auto);", ("u8", "u16")),
        ("usize defaults<type... Ts>(Maybe<Ts>... values := Maybe<u8>:None; Maybe<u16>:None) => Ts:len;",
         "defaults();", ("u8", "u16")),
        ("^ stop() { for {} } void take<type... Ts>(Ts... values) {}",
         "if stopNow { take(stop()); }", ("^",)),
        ("^ stop() { for {} } void take<type T>(Maybe<T>... values) {}",
         "if stopNow { take<u8>(stop()); }", ("u8",)),
        ("usize shared<type... Ts>(Tuple<...Ts> tuple, Maybe<Ts>... values) => Ts:len;",
         "shared(Tuple<u8, u16> [1u8, 2u16], None, b);", ("u8", "u16")),
        ("usize rows<type... Ts>(Tuple<...Ts>... values) => values:len;",
         "Tuple<u8, u16> tuple = [1u8, 2u16]; rows(tuple, tuple, tuple);", ("u8", "u16")),
        ("void projected<type... Ts>(Maybe<Ts[0]> x, Ts[0]* ptr) {}",
         "projected<u8, u16>(a, pointer);", ("u8", "u16")),
        ("usize wide<usize... Ns>(u16[Ns]... values) => Ns:len;",
         'wide("a", "bc");', ("1usize", "2usize")),
        ("trait Measured { usize size<type... Ts>(self, Maybe<Ts>... values) => Ts:len; "
         "usize nested<type... Ts>(self, Maybe<Ts>... values) => Measured:size(self, ...values); } "
         "type Gauge { trait Measured {} }",
         "Gauge gauge = {}; Measured:size(gauge, a, b); Measured:nested(gauge, a, b);", ("Gauge", "Measured", "u8", "u16")),
    )
    for declarations, call, wanted in positive:
        source = f"{base}{declarations}\n{signature} {{ {call} }}"
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, f"{call}: {result.stderr.decode()}")
        dump, = (cast(Dump, row) for row in records("types", result.stdout))
        spelling = {entry["id"]: entry["spelling"] for entry in dump["types"]}
        arguments = {tuple(spelling[i] for i in item["arguments"]) for item in dump["instances"]}
        check(wanted in arguments, f"{call}: {wanted} missing from {arguments}")

    trait_pointer = base + """
trait Measured<type... Ts> { usize size(self, Maybe<Ts>... values) => values:len; }
type Gauge { trait Measured<u8, u16> {} }
usize indirect(Maybe<u8> a, Maybe<u16> b) {
    Gauge gauge = {};
    Measured<u8, u16>* pointer = &gauge as Measured<u8, u16>*;
    return pointer->size(a, b);
}
"""
    result = run(executable, "--emit", "mir", "--literal-code", trait_pointer)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    negative = (
        ("", "count(a, None);", "None", "type.deduction-missing"),
        ("", "count<u8, u16>(b, a);", "b, a", "type.argument-distribution"),
        ("", "count<u8, u16>(a);", "a);", "type.argument-distribution"),
        ("", "entries<Ks := u8; u16, Vs := bool>(x, y);", "(x, y)", "type.pack-length"),
        ("void repeated<type... Ts>(Entry<Ts, Ts>... values) {}", "repeated(x);", "x);", "type.deduction-conflict"),
        ("void shared<type T, type... Ts>(Entry<T, Ts>... values) {}", "shared(x, y);", "y);", "type.deduction-conflict"),
        ("void shared<type... Ts>(Tuple<...Ts> tuple, Maybe<Ts>... values) {}",
         "shared(Tuple<u8, u8> [1u8, 2u8], a, b);", "b);", "type.deduction-conflict"),
        ("^ stop() { for {} }", "count(stop());", "stop()", "type.deduction-missing"),
        ("trait Allowed {} void constrained<Allowed... Ts>(Maybe<Ts>... values) {}", "constrained(a);", "a);", "type.constraint"),
    )
    for declarations, call, at, code in negative:
        source = f"{base}{declarations}\n{signature} {{\n    {call}\n}}"
        result = run(executable, "--emit", "types", "--literal-code", source)
        actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
        want = [(len(source.splitlines()) - 1, call.index(at) + 5, code)]
        check(result.returncode == 1 and actual == want, f"{call}: {actual} != {want}: {result.stderr.decode()}")

    for written, expected in (
        ("Maybe<Ts>... a, Maybe<u8>... b", ["type.pack-adjacent"]),
        ("Maybe<T>... a, Maybe<u8>... b", ["type.pack-adjacent"]),
        ("Slice<Ts>... a, u8[]... b", ["type.pack-adjacent"]),
        ("Entry<T, u8>... a, Entry<u16, T>... b", ["type.pack-adjacent"]),
        ("Entry<T, T>... a, Entry<u8, u16>... b", []),
        ("Maybe<Ts>... a, Us*... b", []),
        ("u8[N]... a, u8[256]... b", []),
        ("u8[N]... a, u8[255]... b", ["type.pack-adjacent"]),
        ("Flag<B>... a, Flag<true>... b", ["type.pack-adjacent"]),
        ("Flag<false>... a, Flag<true>... b", []),
        ("Entry<u8[N], Number<N>>... a, Entry<u8[1], Number<1>>... b", ["type.pack-adjacent"]),
        ("Entry<u8[N], Number<N>>... a, Entry<u8[1], Number<2>>... b", []),
    ):
        source = base + ("type Slice<type E> = E[]; type Flag<bool B> {} type Number<u8 V> {} "
                         f"void probe<type T, type... Ts, type... Us, u8 N, bool B>({written}) {{}}")
        result = run(executable, "--emit", "types", "--literal-code", source)
        second = "... a, "
        line = source.splitlines()[-1]
        column = line.index(second) + len(second) + 1
        want = [(len(source.splitlines()), column, code) for code in expected]
        actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
        check(actual == want, f"{written}: {actual} != {want}: {result.stderr.decode()}")
    result = run(executable, "--emit", "names", "--literal-code", base + "void probe<type... Ts>(Maybe<Ts'bad>... values) {}")
    check([row[-1] for row in diagnostics(result)] == ["resolve.unknown-label"], result.stderr.decode())


def check_signature_expansions(executable: Path) -> None:
    base = """\
type Entry<type K, type V> { public K key; public V value; }
type Tuple<type... Ts> [ public Ts... items; ]
type Nums<usize... Ns> {}
type Two<type A, type... Ts> {}
"""
    types = "type... Ts"
    keys = "type... Ks, type... Vs"
    pair = "u8, u16"
    pairs = "Ks := u8; u16, Vs := bool; u32"
    lengths = "usize... Ns"
    cases = (
        (types, pair, "Tuple<...Entry<Ts, Ts[0]>>", "Tuple<Entry<u8, u8>, Entry<u16, u8>>"),
        (types, pair, "Tuple<...(Entry<Ts, Tuple<...(Ts)>>)>", "Tuple<Entry<u8, Tuple<u8, u16>>, Entry<u16, Tuple<u8, u16>>>"),
        (types, pair, "Tuple<...'a(Tuple<...(Entry<Ts'a, Ts>)>)>", "Tuple<Tuple<Entry<u8, u8>, Entry<u8, u16>>, Tuple<Entry<u16, u8>, Entry<u16, u16>>>"),
        (types, pair, "Tuple<...Entry<Ts, Ts>>", "Tuple<Entry<u8, u8>, Entry<u16, u16>>"),
        (types, pair, "Tuple<...Entry<Ts, u8[Ts:len]>>", "Tuple<Entry<u8, u8[2]>, Entry<u16, u8[2]>>"),
        (keys, pairs, "Tuple<...Entry<Ks, Vs>>", "Tuple<Entry<u8, bool>, Entry<u16, u32>>"),
        (lengths, "2, 3", "Tuple<...u8[Ns]>", "Tuple<u8[2], u8[3]>"),
        (lengths, "2, 3", "Nums<...Ns>*", "Nums<2, 3>*"),
        (lengths, "2, 3", "Nums<...(Ns + 1)>*", "Nums<3, 4>*"),
        (types, pair, "Two<u8, ...Ts>*", "Two<u8, u8, u16>*"),
        (types, pair, "Two<...Ts>*", "Two<u8, u16>*"),
        (types, pair, "Tuple<...Ts*>", "Tuple<u8*, u16*>"),
        (types, pair, "Two<u32, ...Ts*, bool, ...Ts>*", "Two<u32, u8*, u16*, bool, u8, u16>*"),
        (types, "", "Tuple<...Entry<Ts, Ts[0]>>", "Tuple<>"),
        (types, "u8", "Tuple<...Entry<Ts, Ts[0]>>", "Tuple<Entry<u8, u8>>"),
    )
    for parameters, arguments, written, expected in cases:
        source = base + f"""
{written} make<{parameters}>({written} value) => value;
void accept<{parameters}>({written} value) {{ #error_if(type(value) != {expected}, "parameter"); }}
type Holder<{parameters}> {{ public {written} rows; public {written} method(self, {written} value) => value; }}
enum Choice<{parameters}> {{ With({written}), Empty }}
type Direct<{parameters}> = {written};
void inBody<{parameters}>() {{ #error_if({written} != {expected}, "body"); }}
void use({expected} value, Holder<{arguments}>* holder, Choice<{arguments}> choice) {{
    #error_if(type(make<{arguments}>(value)) != {expected}, "return");
    #error_if(type(holder->method(value)) != {expected}, "method");
    #error_if(type(holder->rows) != {expected}, "field");
    #error_if(Direct<{arguments}> != {expected}, "alias");
    match choice {{ With(rows) {{ #error_if(type(rows) != {expected}, "payload"); }} Empty {{}} }};
    accept<{arguments}>(value);
    inBody<{arguments}>();
}}
"""
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, f"{written}: {result.stderr.decode()}")

    deduction = """\
usize two<type... Ts>(Two<u8, ...Ts>* value) => Ts:len;
usize numbers<usize... Ns>(Nums<...Ns>* value) => ...+(Ns);
void both<type... Ts>(Tuple<...Entry<Ts, Ts[0]>> rows, Ts... values) {}
void mapped<type... Ts>(Tuple<...Ts*> pointers) {}
void use(Two<u8, u8, u16>* t, Nums<2, 3>* n, Tuple<Entry<u8, u8>, Entry<u16, u8>> rows,
         Tuple<u8*, u16*> pointers, u8 a, u16 b) {
    two(t); numbers(n); both(rows, a, b); mapped<u8, u16>(pointers);
}
"""
    result = run(executable, "--no-std", "--emit", "types", "--literal-code", base + deduction)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    partial = base + """\
type Partial<type... Ks> {
    public Tuple<...Entry<Ks, Vs>> pair<type... Vs>(self, ~Tuple<...Entry<Ks, Vs>> value) => value;
}
trait Read {
    Tuple<...Entry<Ts, Ts[0]>> read<type... Ts>(self, ~Tuple<...Entry<Ts, Ts[0]>> value);
    Nums<...(Ns + 1)>* next<usize... Ns>(self, Nums<...(Ns + 1)>* value);
    Two<...Ts>* tail<type... Ts>(self, Two<...Ts>* value);
}
type Reader {
    trait Read {
        Tuple<...Entry<Us, Us[0]>> read<type... Us>(self, ~Tuple<...Entry<Us, Us[0]>> value) => value;
        Nums<...(Ms+1)>* next<usize... Ms>(self, Nums<...(Ms+1)>* value) => value;
        Two<...Us>* tail<type... Us>(self, Two<...Us>* value) => value;
    }
}
void use(Partial<u8, u16>* writer, Reader reader, ~Tuple<Entry<u8, bool>, Entry<u16, u32>> mixed,
         ~Tuple<Entry<u8, u8>, Entry<u16, u8>> indexed, Nums<3, 4>* nums, Two<u8, u16>* tail) {
    #error_if(type(writer->pair<bool, u32>(~mixed)) != Tuple<Entry<u8, bool>, Entry<u16, u32>>);
    #error_if(type(Read:read<u8, u16>(reader, ~indexed)) != Tuple<Entry<u8, u8>, Entry<u16, u8>>);
    #error_if(type(Read:next<2, 3>(reader, nums)) != Nums<3, 4>*);
    #error_if(type(Read:tail<u8, u16>(reader, tail)) != Two<u8, u16>*);
}
"""
    result = run(executable, "--no-std", "--emit", "mir", "--literal-code", partial)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    for parameters, arguments, written, expected in (cases[0], cases[5]):
        written_items = written.removeprefix("Tuple<").removesuffix(">")
        expected_items = expected.removeprefix("Tuple<").removesuffix(">")
        required_arguments = "Ts := u8; u16" if parameters == types else arguments
        trait_case = base + f"""
trait Q<type... Rs> {{ Tuple<...Rs> read(self, Tuple<...Rs> value); }}
type Impl<{parameters}> {{
    trait Q<{written_items}> {{
        {written} read(self, {written} value) => dup value;
    }}
}}
type Concrete {{
    trait Q<{expected_items}> {{
        {expected} read(self, {expected} value) => dup value;
    }}
}}
void required<{parameters}, Q<{written_items}> Y>(Y* item) {{}}
type Alias<type... Rs> = Tuple<...Rs>;
type Forward<{parameters}> = Alias<{written_items}>;
[]{written}({written}) callback<{parameters}>([]{written}({written}) value) => value;
void test(Impl<{arguments}>* item, Concrete* fixed, {expected} value, []{expected}({expected}) fn) {{
    required<{required_arguments}>(item);
    required<{required_arguments}>(fixed);
    Q<{expected_items}>* pointer = item as Q<{expected_items}>*;
    #error_if(type(pointer->read(value)) != {expected}, "trait pointer");
    #error_if(type(callback<{arguments}>(fn)) != []{expected}({expected}), "closure return");
    #error_if(Forward<{arguments}> != {expected}, "forwarded alias");
}}
"""
        result = run(executable, "--no-std", "--emit", "mir", "--literal-code", trait_case)
        check(result.returncode == 0 and not result.stderr, f"{written}: {result.stderr.decode()}")

    established = base + """\
enum E { Item }
enum F { Item }
trait MarkerA {}
trait MarkerB {}
type Enums<enum... Es> {}
type Traits<trait... Ts> {}
type Forward<enum... Es, trait... Ts> {
    public Enums<...Es>* enums;
    public Traits<...Ts>* traits;
}
void use(Forward<Es := E; F, Ts := MarkerA; MarkerB>* value) {
    #error_if(type(value->enums) != Enums<E, F>* || type(value->traits) != Traits<MarkerA, MarkerB>*);
}
"""
    result = run(executable, "--no-std", "--emit", "types", "--literal-code", established)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    failures = (
        ("type Split<type... Ks, type... Vs> { public Tuple<...Entry<Ks, Vs>> rows; }\n"
         "void bad(Split<Ks := u8; u16, Vs := bool> a, Split<Ks := u8; u16, Vs := bool> b) {}",
         "...Entry", "type.pack-length"),
        ("Two<...Ts>* first<type... Ts>() { for {} }\n"
         "void bad() { first(); first(); }", "<...Ts>", "type.deduction-missing"),
        ("void bad<type... Ts>(Tuple<...Nope<Ts>> value) {}", "Nope", "type.unknown-name"),
    ) + tuple(
        (f"void bad<{parameters}>({written}* ptr) {{ ptr->missing; }}", "missing", "type.unknown-member")
        for parameters, written in (
            (types, "Tuple<...Ts>"), (types, "Tuple<...Entry<Ts, Ts[0]>>"),
            (lengths, "Nums<...Ns>"), (types, "Two<u8, ...Ts>"),
        )
    )
    for probe, site, code in failures:
        source = base + probe
        at = len(base) + probe.index(site)
        line = source.count("\n", 0, at) + 1
        column = at - source.rfind("\n", 0, at)
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", source)
        actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
        check(actual == [(line, column, code)], f"{probe}: {actual}: {result.stderr.decode()}")
        if code == "type.pack-length":
            check(b"Instantiated here" in result.stderr, result.stderr.decode())

    for declaration, call, written in (
        ("void mapped<type... Ts>(Tuple<...Ts*> pointers) {}", "mapped<u8, u16>(value)", "Tuple<u16*, u8*>"),
        ("void mapped<type... Ts>(Tuple<...Ts*> pointers) {}", "mapped(value)", "Tuple<u8*, u16*>"),
        ("void fixed<type... Ts>(Two<u8, ...Ts>* value) {}", "fixed(value)", "Two<u16, bool>*"),
        ("void values<usize... Ns>(Nums<...Ns>* value) {}", "values<2, 4>(value)", "Nums<2, 3>*"),
        ("void both<type... Ts>(Tuple<...Entry<Ts, Ts[0]>> rows, Ts... values) {}",
         "both(value, a, b)", "Tuple<Entry<u8, u8>, Entry<u16, u16>>"),
    ):
        probe = base + f"{declaration}\nvoid bad({written} value, u8 a, u16 b) {{ {call}; }}"
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", probe)
        column = probe.splitlines()[-1].rindex(call) + call.index("(value") + 2
        check([(row[1], row[2], row[-1]) for row in diagnostics(result)] == [(len(probe.splitlines()), column, "type.mismatch")],
              f"{call}: {result.stderr.decode()}")


PACK_REVIEW_TYPES = """\
enum Maybe<type T> { Some(T), None }
type Entry<type K, type V> { public K key; public V value; }
type Tuple<type... Ts> [ public Ts... items; ]
type Slice<type T> = T[];
type Nums<usize... Ns> {}
"""


def check_reviewed_pack_signatures(executable: Path) -> None:
    types = "type... Ts"
    pairs = "type... Ks, type... Vs"
    sizes = "usize... Ns"
    rename = {"Ts": "Us", "T": "U", "Ks": "Ls", "Vs": "Ws", "Ns": "Ms"}

    def renamed(source: str) -> str:
        return re.sub(r"\b(Ts|T|Ks|Vs|Ns)\b", lambda match: rename[match[0]], source)

    ok = (
        (types, "Ts*"), (types, "Slice<Ts>"), (types, "Maybe<Ts>"), (types, "Maybe<Ts>!"),
        (types, "~Maybe<Ts>"), (pairs, "Entry<Ks, Vs>"), (types, "Entry<Ts, Tuple<...Ts>>"),
        ("type T, type... Ts", "Entry<T, Ts>"), (types, "Ts[0]"),
        (sizes, "u8[Ns]"), (sizes, "u8[(Ns + 1)]"), (types, "u8[Ts:len]"),
        (types, "[]Ts(Ts)"), (types, "Ts"),
    )
    bad = (
        (types, "Maybe<Ts>", types, "Ts*"),
        (pairs, "Entry<Ks, Vs>", pairs, "Entry<Vs, Ks>"),
        (types, "Ts[0]", types, "Ts[1]"),
        (types, "Entry<Ts, Ts[0]>", types, "Entry<Ts, Ts>"),
        (sizes, "u8[Ns]", "u8... Ns", "u8[Ns]"),
    )
    for parameters, pattern, supplied, implementation, valid in (
        *((parameters, pattern, parameters, pattern, True) for parameters, pattern in ok),
        *((*row, False) for row in bad),
    ):
        for distinct in (False, True):
            impl_params = renamed(supplied) if distinct else supplied
            impl_type = renamed(implementation) if distinct else implementation
            source = PACK_REVIEW_TYPES + f"""
trait Counter {{ usize count<{parameters}>(self, {pattern}... values); }}
type Gauge {{
    trait Counter {{ usize count<{impl_params}>(self, {impl_type}... values) => values:len; }}
}}
void use(Gauge gauge) {{}}
"""
            result = run(executable, "--emit", "types", "--literal-code", source)
            actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
            line = len(PACK_REVIEW_TYPES.splitlines()) + 4
            expected = [] if valid else [(line, 27, "type.trait-signature")]
            check(actual == expected, f"{pattern} / {impl_type}: {actual} != {expected}: {result.stderr.decode()}")

    extra = PACK_REVIEW_TYPES + """\
trait Sized<type... Ts> { usize size(self, Maybe<Ts>... values); }
type Group<type... Us> {
    trait Sized<...Us> { usize size(self, Maybe<Us>... values) => Us:len; }
}
trait Static { usize size<type... Ts>([]Ts(Ts)... values); }
type GroupStatic { trait Static { usize size<type... Us>([]Us(Us)... values) => Us:len; } }
void use(Group<u8, u16> group, GroupStatic item, Maybe<u8> a, Maybe<u16> b) {
    Sized<u8, u16>:size(group, a, b);
}
"""
    result = run(executable, "--emit", "types", "--literal-code", extra)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def check_separate_pack_parameters(executable: Path) -> None:
    declarations = PACK_REVIEW_TYPES + """\
type Pair { public u8 first; public u16 second; }
trait Sink<type... Ts> { void put(self, Ts... values); }
trait Own<type... Ts> { void put(self, ~Ts... values); }
trait Edit<type... Ts> { void put(self, Ts!... values); }
trait Blocks<usize... Ns> { void put(self, u8[Ns]... blocks); }
trait Flags { void put(self, bool... values); }
trait Visit { void put<type... Vs>(self, Vs... values); }
trait Single { void put(self, u8 value); }
trait Around<type... Ts> { void put(self, bool head, Ts... values, bool tail); }
trait Static<type... Ts> { void put(Ts... values); }
trait Wrapped<type... Ts> { void put(self, Maybe<Ts>... values); }
trait Partial<type... Ts> { void put(self, Ts... values, Pair pair) ~pair.first; }
trait Alias<type... Ts> = Sink<...Ts>;
trait Rows<type... Ts> { void put(self, Tuple<...Ts>... rows); }
trait Indexed<type... Ts> { void put(self, Ts[0]... values); }
"""
    cases = (
        ("Sink<u8, u16>", "", "put(self, u8 small, u16 large)", "", True),
        ("Sink<>", "", "put(self)", "", True),
        ("Sink<u8, ...Us>", "type... Us", "put(self, u8 first, Us... rest)",
         "void use(Gauge<> zero, Gauge<u16, u32> two) { zero.put(1); two.put(1, 2, 3); }", True),
        ("Own<u8, u16>", "", "put(self, ~u8! small, ~u16 large)", "", True),
        ("Edit<u8>", "", "put(self, u8! value)", "", True),
        ("Blocks<2, 3>", "", "put(self, u8[2] head, u8[3] tail)", "", True),
        ("Sink<u8, u16>", "", "put(self, u16 large, u8 small)", "", False),
        ("Sink<u8, u16>", "", "put(self, u8 small)", "", False),
        ("Sink<u8, u16>", "", "put(self, u8 small, u32 large)", "", False),
        ("Sink<u8, u16>", "", "put(self, u8! small, u16 large)", "", False),
        ("Sink<u8, u16>", "", "put(self!, u8 small, u16 large)", "", False),
        ("Own<u8, u16>", "", "put(self, u8 small, ~u16 large)", "", False),
        ("Sink<u8>", "", "put(self, u8... values)", "", False),
        ("Flags", "", "put(self, bool flag)", "", False),
        ("Visit", "", "put<type... Ws>(self, u8 value)", "", False),
        ("Single", "type... Us", "put(self, Us... values)", "void use(Gauge<u8> a) { a.put(1); }", True),
        ("Single", "type... Us", "put(self, Us... values)", "void use(Gauge<u16> a) {}", False),
        ("Around<u8, u16>", "", "put(self, bool start, u8 a, u16 b, bool end)", "", True),
        ("Around<u8, u16>", "", "put(self, u8 a, bool start, u16 b, bool end)", "", False),
        ("Sink<...Us, u16>", "type... Us", "put(self, Us... rest, u16 last)",
         "void use(Gauge<u8> a) { a.put(1, 2); }", True),
        ("Sink<u8, ...Us>", "type... Us", "put(self, u16 first, Us... rest)", "", False),
        ("Static<u8, u16>", "", "put(u8 small, u16 large)", "void use() { (Static<u8, u16> in Gauge):put(1, 2); }", True),
        ("Wrapped<u8, u16>", "", "put(self, Maybe<u8> small, Maybe<u16> large)", "", True),
        ("Wrapped<u8, ...Us>", "type... Us", "put(self, Maybe<u8> first, Maybe<Us>... rest)",
         "void use(Gauge<u16> a, Maybe<u8> first, Maybe<u16> second) { a.put(first, second); }", True),
        ("Wrapped<u8, ...Us>", "type... Us", "put(self, Maybe<u16> first, Maybe<Us>... rest)", "", False),
        ("Partial<u8, u16>", "", "put(self, u8 small, u16 large, Pair both) ~both.first", "", True),
        ("Partial<u8, u16>", "", "put(self, u8 small, u16 large, Pair both) ~both.second", "", False),
        ("Alias<u8, u16>", "", "put(self, u8 small, u16 large)", "void use(Gauge a) { Alias<u8, u16>:put(a, 1, 2); }", True),
        ("Rows<u8, u16>", "", "put(self, Tuple<u8, u16> row)", "", False),
        ("Indexed<u8, u16>", "", "put(self, u8 value)", "", False),
    )
    for trait, parameters, signature, use, valid in cases:
        generic = f"<{parameters}>" if parameters else ""
        method = f"    void {signature} {{}}"
        for external in (False, True):
            if external:
                impl = f"type Gauge{generic} {{}}\ntrait {trait} in Gauge{generic} {{\n{method}\n}}"
            else:
                impl = f"type Gauge{generic} {{\ntrait {trait} {{\n{method}\n}}\n}}"
            source = f"{declarations}{impl}\n{use}"
            result = run(executable, "--no-std", "--emit", "types", "--literal-code", source)
            actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
            expected = [] if valid else [(source.splitlines().index(method) + 1, method.index("put") + 1, "type.trait-signature")]
            check(result.returncode == int(not valid) and actual == expected,
                  f"{trait} / {signature} (external={external}): {result.stderr.decode()}")

    printer = declarations + "type Printer { trait Sink<u8, u16> { void put(self, u8 small, u16 large) {} } }\n"
    for call, site, issue in (
        ("Sink<u8, u16>:put(printer, values := 1; 2)", "", ""),
        ("(Sink<u8, u16> in Printer):put(printer, values := 1; 2)", "", ""),
        ("(Sink<u8, u16> in printer).put(values := 1; 2)", "", ""),
        ("Sink<u8, u16>:put(values := 1; 2, printer)", "printer)", "type.argument-style"),
        ("(Sink<u8, u16> in printer).put(small := 1, large := 2)", "small", "type.argument-name"),
    ):
        use = f"void use(Printer printer) {{ {call}; }}"
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", printer + use)
        actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
        expected = [(len(printer.splitlines()) + 1, use.index(site, use.index("{")) + 1, issue)] if issue else []
        check(result.returncode == int(bool(issue)) and actual == expected, f"{call}: {result.stderr.decode()}")


def check_indexed_comptime_packs(executable: Path) -> None:
    base = PACK_REVIEW_TYPES + """\
type P<usize M> {}
type Pair<usize M, usize N> {}
type Traits<trait... Rs> {}
type Traits1<trait R> {}
type Flags<bool... Bs> {}
type Bytes<u8... Ns> {}
trait X {}
trait Y {}
enum First { Item }
enum Second { Item }
"""
    sizes = "usize... Ns"
    cases = (
        (sizes, "2, 3", "Nums<...(Ns * Ns[0])>", "Nums<4, 6>"),
        (sizes, "2, 3", "Tuple<...Pair<Ns, Ns[0]>>", "Tuple<Pair<2, 2>, Pair<3, 2>>"),
        (sizes, "2, 3", "Nums<...Ns, Ns[0]>", "Nums<2, 3, 2>"),
        (sizes, "2, 3", "Tuple<...'a(Nums<...(Ns'a * Ns[1] + Ns)>)>", "Tuple<Nums<8, 9>, Nums<11, 12>>"),
        (sizes, "2, 3", "Nums<Ns[0]>", "Nums<2>"),
        (sizes, "2, 3", "P<Ns[1]>", "P<3>"),
        (sizes, "2, 3", "P<(Ns[1] + 1)>", "P<4>"),
        (sizes, "2, 3", "P<Ns[(Ns:len - 1)]>", "P<3>"),
        ("trait... Rs", "X, Y", "Traits<...Rs, Rs[0]>", "Traits<X, Y, X>"),
        ("trait... Rs", "X, Y", "Traits1<Rs[1]>", "Traits1<Y>"),
        ("bool... Bs", "true, false", "Flags<...(Bs && Bs[0])>", "Flags<true, false>"),
        ("u8... Ns", "2, 3", "Bytes<...(Ns * Ns[0])>", "Bytes<4, 6>"),
        ("usize... Ns, usize... Ms", "Ns := 2; 3, Ms := 4; 5", "Nums<...(Ms * Ns[1])>", "Nums<12, 15>"),
        (sizes, "", "Nums<...(Ns * Ns[0])>", "Nums<>"),
        (sizes, "2, 3", "u8[Ns[0]]", "u8[2]"),
        (sizes, "2, 3", "Nums<...(Ns * Ns:len)>", "Nums<4, 6>"),
        ("type... Ts", "u8, u16", "Tuple<Ts[0]>", "Tuple<u8>"),
        ("enum... Es", "First, Second", "Tuple<Es[0]>", "Tuple<First>"),
    )
    for parameters, arguments, written, expected in cases:
        source = base + f"""
type Holder<{parameters}> {{ public {written} field; }}
type Alias<{parameters}> = {written};
{written} copy<{parameters}>(~{written} value) => value;
void body<{parameters}>() {{ #error_if({written} != {expected}, "body"); }}
void use(Holder<{arguments}>* holder, ~{expected} value) {{
    #error_if(type(holder->field) != {expected}, "field");
    #error_if(type(copy<{arguments}>(~value)) != {expected}, "signature");
    #error_if(Alias<{arguments}> != {expected}, "alias");
    body<{arguments}>();
}}
"""
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, f"{written}: {result.stderr.decode()}")

    runtime = base + """\
usize count<usize... Ns>(u8[(Ns + Ns[0])]... values) => values:len;
usize fold<usize... Ns>() => ...+(Ns * Ns[0]);
void use(u8[4] a, u8[5] b) {
    count<2, 3>(a, b);
    fold<2, 3>();
}
"""
    result = run(executable, "--emit", "mir", "--literal-code", runtime)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    for probe, code in (
        ("void bad<type... Ts>(Tuple<...Nope<Ts>> value) {}", "type.unknown-name"),
        ("void bad<usize... Ns>(Nums<...(Ns * Nope)> value) {}", "type.unknown-name"),
        ("void bad<usize... Ns>(Nums<...(Ns * true)> value) {}", "type.binary-operator"),
        ("type Indexed<usize... Ns> = P<Ns[0]>; type Empty = Indexed<>;", "type.pack-index"),
        ("void count<usize... Ns>(u8[(Ns + Ns[0])]... values) {} void bad(u8[4] a, u8[3] b) { count<2, 3>(a, b); }",
         "type.argument-distribution"),
        ("void count<usize... Ns>(u8[(Ns + Ns[0])]... values) {} void bad(u8[4] a, u8[5] b) { count(a, b); }",
         "type.deduction-missing"),
    ):
        result = run(executable, "--emit", "types", "--literal-code", base + probe)
        check([row[-1] for row in diagnostics(result)] == [code], f"{probe}: {result.stderr.decode()}")


def check_pack_instantiation_diagnostics(executable: Path) -> None:
    for field, site, code, parameters, first, other in (
        ("Tuple<...Entry<Ts, Ts[2]>>*", "2]", "type.pack-index", "type... Ts", "u8, bool", "u8"),
        ("Maybe<Ts[2]>*", "2]", "type.pack-index", "type... Ts", "u8, bool", "u8"),
        ("u8[N - 3]*", "N - 3", "type.integer-operation", "usize N", "1", "2"),
    ):
        declaration = f"type Table<{parameters}> {{ public {field} rows; }}"
        for uses, count in (
            (f"void use(Table<{first}>* a) {{ a->rows; a->rows; }}", 1),
            (f"void use(Table<{first}>* a) {{ a->rows; }} void again(Table<{first}>* a) {{ a->rows; }}", 1),
            (f"void use(Table<{first}>* a) {{ a->rows; }} void again(Table<{other}>* a) {{ a->rows; }}", 2),
        ):
            result = run(executable, "--emit", "types", "--literal-code", f"{PACK_REVIEW_TYPES}{declaration}\n{uses}")
            want = (len(PACK_REVIEW_TYPES.splitlines()) + 1, declaration.index(site) + 1, code)
            actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
            check(actual == [want] * count, f"{field}: {actual}: {result.stderr.decode()}")
            check(result.stderr.count(b"Instantiated here") == count, result.stderr.decode())

    definition = "void take<type... Ts>(Ts[2]... values) {}"
    result = run(executable, "--emit", "types", "--literal-code", definition + "\nvoid use(u8 a) { take<u8, u16>(a); }")
    actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
    check(actual == [(1, definition.index("2]") + 1, "type.pack-index")], result.stderr.decode())

    for declaration, uses in (
        ("enum Choice<type... Ts> { Item(Tuple<...Entry<Ts, Ts[2]>>), Empty }",
         "void first(Choice<u8, bool>* a) {} void second(Choice<u8, bool>* a) {}"),
        ("void take<type... Ts>(Tuple<...Entry<Ts, Ts[2]>>* value) {}",
         "void first(Tuple<>* a) { take<u8, bool>(a); take<u8, bool>(a); }"),
    ):
        result = run(executable, "--emit", "types", "--literal-code", f"{PACK_REVIEW_TYPES}{declaration}\n{uses}")
        want = (len(PACK_REVIEW_TYPES.splitlines()) + 1, declaration.index("2]") + 1, "type.pack-index")
        actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
        check(actual == [want] and result.stderr.count(b"Instantiated here") == 1, result.stderr.decode())


def check_field_packs(executable: Path) -> None:
    header = "type Tuple<type... Ts> [ public Ts... items; ] "
    cases = (
        ("void f(Tuple<u8>! t) { for auto i in t.items { i = 7; } }", "own.immutable"),
        ("void f(Tuple<u8>! t) { for auto i in t.items { ~i; } }", "own.not-owned"),
        ("void f(Tuple<u8> t) { for auto! i in t.items! {} }", "type.pack-iteration"),
        ("void f(Tuple<u8>* p) { p->items[0] = 7; }", "own.immutable"),
        ("void f(Tuple<u8> t, usize i) { auto x = t.items[i]; }", "type.pack-index"),
        ("void f(Tuple<> t) { auto x = t.items[0]; }", "type.pack-index"),
        ("void f(Tuple<u8> t) { auto x = Tuple<u8>:items; }", "type.field-pack-path"),
        ("void f(~Tuple<u8, u16> t) { ~t.items[0]; u8 x = t.(Tuple<u8, u16>:type:fields[0]); }", "own.use-void"),
        ("void f(Tuple<u8> t, Tuple<u8, u16> u) { bool same = ...&&(t.items == u.items); }", "type.pack-length"),
        ("void g(u8... x) {} void f() { g(x := 1; true); }", "type.mismatch"),
        ("void g(u8... x) {} void f() { g(x := 1, x := 2); }", "type.duplicate-argument"),
    )
    for source, expected in cases:
        result = run(executable, "--no-std", "--emit", "mir", "--literal-code", header + source)
        check(result.returncode == 1 and [item[-1] for item in diagnostics(result)] == [expected],
              f"{source}\n{result.stderr.decode()}")