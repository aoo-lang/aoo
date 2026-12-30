from pathlib import Path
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