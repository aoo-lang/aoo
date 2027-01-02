"""Verify unused-name diagnostics, editor edits and scope-exit hovers."""

from __future__ import annotations

import argparse
from pathlib import Path
import re

import check_process
from check_runner import CheckRunner, add_jobs, isolated
from lsp_checks.client import Client, Message, server
from test_frontend import check, diagnostic_messages, run


def warnings(compiler: Path, source: str, *files: str | Path, shipped_std: bool = False) -> set[tuple[str, str]]:
    result = run(compiler, *files, "--literal-code", source, "--emit", "types", unused=True, shipped_std=shipped_std)
    issues = diagnostic_messages(result)
    check(result.returncode == 0, result.stderr.decode())
    return {(match[7], name[1]) for match, message in issues if match[7].startswith("unused.")
            if (name := re.search(r"The \w+ .([^ .]+). is never used\.", message))}


def binding_rules(compiler: Path, root: Path) -> None:
    library = root / "library.aoo"
    library.write_text("""module lib;
export type Value { public u8 byte; }
export u8 used() => 1;
export u8 qualified() => 2;
export u8 other() => 3;
export trait Read { u8 read(self); }
export trait Skip { u8 skip(self); }
trait Read in Value { u8 read(self) => self.byte; }
export type Iterable { public u8* data; }
export trait Scan { u8*~>void op in(self); }
trait Scan in Iterable { u8*~>void op in(self) { yield self.data; } }
export type Window { u8[] op[..](self, usize..usize range) => []; }
export trait Endpoint { usize op..(self); }
trait Endpoint in Window { usize op..(self) => 0; }
""", encoding="utf-8")
    source = """import module lib;
import lib:{Value, qualified, other as _other, Read as Readable, Skip};
import lib:used;
import lib:used;
void inspect<type T>(T value) { u8 _byte = value.read(); }
i32 main() {
    Value value = {byte = used()};
    inspect(value);
    return lib:qualified() as i32;
}
"""
    check(warnings(compiler, source, library) == {
        ("unused.import", "qualified"), ("unused.import", "_other"), ("unused.import", "Skip"),
    }, "path roots, repeated imports and trait aliases must be distinguished")
    uninstantiated = source.replace("    inspect(value);\n", "").replace(
        "lib:qualified() as i32", "(lib:qualified() + value.byte) as i32")
    check(warnings(compiler, uninstantiated, library) == {
        ("unused.import", "qualified"), ("unused.import", "_other"), ("unused.import", "Skip"),
        ("unused.declaration", "inspect"),
    }, "an uninstantiated lookup uses the visible traits with a matching member")
    iteration = """import lib:{Iterable, Scan as Items, Skip};
bool has(Iterable iterable) {
    for (auto _item in iterable) return true;
    return false;
}
i32 main() {
    u8 value = 1;
    return if (has({data = &value})) 0 else 1;
}
"""
    check(warnings(compiler, iteration, library) == {("unused.import", "Skip")}, "iteration uses the trait alias")
    slicing = """import lib:{Window, Endpoint as End, Skip};
u8[] all(Window value) => value[..];
i32 main() => all({}).len() as i32;
"""
    check(warnings(compiler, slicing, library) == {("unused.import", "Skip")}, "slicing uses the end operator's trait alias")
    source = """import lib:{qualified as void, used as named, *};
i32 main() => named() as i32;
"""
    check(warnings(compiler, source, library) == {("unused.import", "*")}, "wildcard owns its remaining bindings")
    check(not warnings(compiler, source.replace("named() as i32", "(named() + other()) as i32"), library), "a wildcard use suppresses the wildcard")
    source = """import lib:qualified;
import lib:other;
if false { u8 fromElse() => qualified(); }
i32 main() => 0;
"""
    check(warnings(compiler, source, library) == {("unused.import", "other")}, "inactive top-level branches reference import roots")

    source = """type Item { public u8 value; }
trait Take { u8 take(self); }
trait Take in Item { u8 take(self) => self.value; }
void generic<type T>(~T resource, ~T* pointer, ~T[] slice) {}
void view(u8! value) { value = 7; }
u8 constant(u8 argument) => 3;
type Counter {
    public u8 value;
    Counter op+(self, u8 delta) => {value = self.value + delta};
}
i32 main() {
    u8! writeOnly = 0;
    writeOnly++;
    u8! readBack = 0;
    readBack = readBack + 1;
    u8! cell = 0;
    u8!* address = &cell!;
    *address = 2;
    view(cell!);
    Counter! overloaded = {value = 0};
    overloaded += 1;
    auto callable = constant as u8(u8);
    return callable(readBack) as i32;
}
"""
    check(warnings(compiler, source) == {
        ("unused.declaration", "Item"), ("unused.declaration", "generic"),
        ("unused.parameter", "pointer"), ("unused.parameter", "slice"), ("unused.variable", "writeOnly"),
    }, "write-only places, function values, self use and symbolic destruction")
    source = """void incomplete(u8 outer) {
    { u8 otherScope = 0; }
    u8 visible = outer;
    {...}
}
"""
    result = run(compiler, "--literal-code", source, "--emit", "types", unused=True)
    issues = diagnostic_messages(result)
    check([match[7] for match, _ in issues] == ["parse.hole", "unused.variable"] and "otherScope" in issues[-1][1],
          result.stderr.decode())
    unknown = run(compiler, "--literal-code", "void f() { u8 unused = 0; missing(); }", "--emit", "types", unused=True)
    check(b"The variable \x60unused\x60 is never used." in unknown.stderr, unknown.stderr.decode())


def operators_and_packs(compiler: Path, _root: Path) -> None:
    operators = """type _V {
    public u8 x;
    _V op+(self, _V other) { u8 local = 1; return {x = self.x}; }
    _V op-(_V left, self) => {x = self.x};
    _V op-(self) => {x = self.x};
}
enum _Choice { One, Two
    _Choice op+(self, _Choice right) => One;
}
trait _Times {
    _V op*(self, _V other);
    _V op/(self, _V other) => {x = 1};
}
trait _Times in _V { _V op*(self, _V other) => {x = self.x}; }
void _ordinary(u8 argument) {}
"""
    check(warnings(compiler, operators) == {("unused.variable", "local"), ("unused.parameter", "argument")},
          "operator parameters are exempt, independently of their receiver, body or enclosing declaration")

    packs = """import std:text:String;
enum Maybe<type T> { Some(T), None }
void _consume<type... Ts>(~Ts... values) {}
void _release<type... Ts>(~Maybe<Ts>... values) {}
void _names<type T>(~String... values) {}
void _plain(~String... values) {}
void _pointers<type... Ts>(~Ts*... pointers) {}
void _bytes(~u8... bytes) {}
void _views<type... Ts>(Ts... views) {}
"""
    expected = {("unused.parameter", name) for name in ("pointers", "bytes", "views")}
    for calls in ("", """i32 main() {
    u8 byte = 1;
    String text = String:new("text");
    _consume(1u8); _consume(String:new("owned"));
    _release(Maybe<u8>:Some(1)); _release(Maybe<String>:Some(String:new("owned")));
    _names<u8>(String:new("generic")); _plain(String:new("plain"));
    _pointers(&byte); _pointers(&text);
    _bytes(1); _views(byte); _views(text);
    return 0;
}
"""):
        reported = warnings(compiler, packs + calls, shipped_std=True)
        check(reported == expected, repr(reported))


def pack_iteration(compiler: Path, _root: Path) -> None:
    loops = """import std:container:Array;
type Row<type... Ts> [ public Ts... items; ]
void _bump<type... Ts>(Ts!... values) {
    for (auto! value in values!) value += 1;
    for (auto ignored in values) {}
}
void _raise(Row<u8, u16>! row) {
    for (auto! item in row.items!) item += 1;
    for (auto ignoredField in row.items) {}
}
void _genericRaise<type... Ts>(Row<...Ts>! row) {
    for (auto! item in row.items!) item += 1;
    for (auto ignoredGenericField in row.items) {}
}
void _otherViews(u8[2]! array, u8![] slice, Array<u8>! container) {
    for (auto! arrayItem in array!) arrayItem += 1;
    for (auto! sliceItem in slice) sliceItem += 1;
    for (auto! containerItem in container!) containerItem += 1;
    for (u8! index in 0..3) index += 1;
}
"""
    expected = {("unused.variable", name) for name in ("ignored", "ignoredField", "ignoredGenericField", "index")}
    for calls in ("", """i32 main() {
    u8! small = 1;
    u16! large = 2;
    Row<u8, u16>! row = [1, 2];
    _bump(small!, large!);
    _raise(row!);
    _genericRaise(row!);
    return 0;
}
"""):
        reported = warnings(compiler, loops + calls, shipped_std=True)
        check(reported == expected, repr(reported))


def discarded_colons(compiler: Path, root: Path) -> None:
    library = root / "library.aoo"
    public_names = ("Value", "Other", "PrivateType", "PublicTrait", "PrivateTrait", "PublicTop", "PrivateTop", "Failure")
    library.write_text("module lib;\n" + "\n".join(f"export type {name} {{}}" for name in public_names)
                       + "\nexport u8 one() => 1;", encoding="utf-8")
    source = """import module lib;
import lib:{Value, Other, PrivateType, PublicTrait, PrivateTrait, PublicTop, PrivateTop, Failure, one};
if false {
    type Hidden {
    public:Value v;
        Other o;
    private:PrivateType p;
    }
    trait HiddenTrait {
    public:PublicTrait get(self);
    private:/* comment */PrivateTrait take(self);
    }
    enum HiddenEnum { Success, else:Failure, }
    u8 qualified() => lib:one();
public:PublicTop show() => {};
private:PrivateTop hide() => {};
}
i32 main() => 0;
"""
    reported = warnings(compiler, source, library)
    check(reported == {("unused.import", "one")}, repr(reported))


def parameterized_destruction(compiler: Path, _root: Path) -> None:
    source = """type G { public u8 v; ~self {} }
type Pair<type T> { public T a; public T b; }
type Row<type T> [ public T x; public T y; ]
type Tiny = u8;
void _packed<type T, type... Ts>(~T first, ~Ts... rest) {}
void _split<type T>(~Pair<T> p) { auto {a, b} = p; }
void _row<type T>(~Row<T> p) { auto [a, b] = p; }
void _primitive<type... Ts>(~u8 first, Ts... xs) {}
void _pointer<type T, type... Ts>(~T* first, Ts... xs) {}
void _view<type T, type... Ts>(T first, Ts... xs) {}
void _ordinary() { auto ordinary = 1u8; }
void _generic<type T>() { auto inferred = 1u8; }

trait _Eat { void eat(self); }
trait _Taste { void taste(self); }
type _Lone<type T> {
    public T item;
    ~self { G g = {v = 1}; u8 n = 1; auto unknown = 1u8; Tiny alias = 1; }
    trait _Taste { void taste(self) { G inlineValue = {v = 1}; } }
}
trait _Eat in _Lone<type T> {
    void eat(self) { G externalValue = {v = 1}; }
}
enum _Choice<type T> { Option(T)
    ~self { G enumValue = {v = 1}; }
}
void _each<type... Ts>(Ts... xs) {
    for (auto x in xs) { G loopValue = {v = 1}; type(x) _copy = dup x; }
    for (auto ignored in xs) {}
}
void _plainEach(u8... xs) { for (auto ignoredPlain in xs) {} }
void _sized<type T>(T _x) {
    match T:type:size { 1 { G one = {v = 1}; } else { G other = {v = 2}; } };
}
void _count(~G first, u8... xs) { G countValue = {v = 1}; u8 _n = xs:len as u8; }
"""
    expected = {("unused.parameter", name) for name in ("first", "xs")}
    expected |= {("unused.variable", name) for name in ("ordinary", "inferred", "n", "ignored", "ignoredPlain")}
    instances = (
        "",
        """i32 main() {
    _packed(1u8, 2u8);
    _split(Pair<u8> {a = 1, b = 2});
    _row(Row<u8> [1, 2]);
    _Lone<u8> _lone = {item = 1};
    _count(G {v = 1}, 2u8);
    return 0;
}
""",
        """i32 main() {
    _packed(G {v = 1}, G {v = 2});
    _split(Pair<G> {a = {v = 1}, b = {v = 2}});
    _row(Row<G> [{v = 1}, {v = 2}]);
    _count(G {v = 1}, 2u8);
    return 0;
}
""",
    )
    for program in instances:
        result = run(compiler, "--literal-code", source + program, "--emit", "types", unused=True)
        check(result.returncode == 0, result.stderr.decode())
        issues = diagnostic_messages(result)
        warnings_at = {(match[7], int(match[2]), issue) for match, issue in issues if match[7].startswith("unused.")}
        reported = {(code, issue.split("`")[1]) for code, _, issue in warnings_at}
        check(reported == expected and len(warnings_at) == 11, result.stderr.decode())
        first = [source.splitlines()[line - 1].strip().split("<")[0] for _, line, issue in warnings_at
                 if "`first`" in issue]
        check(set(first) == {"void _primitive", "void _pointer", "void _view"}, repr(first))


def warning_options(compiler: Path, root: Path) -> None:
    source = "void f(u8 width) {} i32 main() => 0;"
    for args, expected, code in (
        ((), {"unused.declaration", "unused.parameter"}, 0),
        (("--no-warning", "unused.parameter"), {"unused.declaration"}, 0),
        (("--no-warning", "all", "--warning", "unused.parameter"), {"unused.parameter"}, 0),
        (("--warning", "unused.parameter", "--no-warning", "all"), set(), 0),
        (("--no-warning", "all", "--warning", "all"), {"unused.declaration", "unused.parameter"}, 0),
        (("--warnings-as-errors",), {"unused.declaration", "unused.parameter"}, 1),
        (("--warnings-as-errors", "--no-warnings-as-errors"), {"unused.declaration", "unused.parameter"}, 0),
        (("--warnings-as-errors", "--no-warning", "all"), set(), 0),
    ):
        result = run(compiler, "--literal-code", source, "--emit", "types", *args, unused=True)
        issues = diagnostic_messages(result)
        check(result.returncode == code and {issue[7] for issue, _ in issues} == expected and result.stdout,
              f"{args}: {result.stderr.decode()}")
        check(all(issue[6] == ("error" if code else "warning") for issue, _ in issues), repr(issues))
    for spelling in ("c.1", "unused.parameters"):
        invalid = run(compiler, "--literal-code", source, "--emit", "types", "--warning", spelling, unused=True)
        check(invalid.returncode != 0 and b"Unknown warning code" in invalid.stderr, repr(invalid))
    for stage in ("token", "cst", "ast", "names"):
        result = run(compiler, "--literal-code", source, "--emit", stage, "--warnings-as-errors", unused=True)
        check(result.returncode == 0 and not result.stderr, repr(result))
    objects = root / "cannot-emit.obj"
    result = run(compiler, "--literal-code", source, "--emit", f"obj={objects}", "--warnings-as-errors", unused=True)
    check(result.returncode == 1 and not objects.exists(), repr(result))
    header = root / "warning.h"
    header.write_text("#warning The header warned\n", encoding="utf-8")
    for flags, expected, code in (
        ((), b"warning: The header warned", 0),
        (("--no-warning", "all"), b"", 0),
        (("--warnings-as-errors",), b"error[c.", 1),
    ):
        result = run(compiler, header, "--literal-code", "i32 main() => 0;", "--emit", "types", *flags, unused=True)
        check(result.returncode == code and (expected in result.stderr if expected else not result.stderr), repr(result))


def shipped_standard_library(compiler: Path, _root: Path) -> None:
    result = run(compiler, "--emit", "mir", "--literal-code", "i32 main() => 0;", shipped_std=True, unused=True)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def mir_unchanged(compiler: Path, _root: Path) -> None:
    source = "void unused<type T>(~T value) {} i32 main() { unused<u8>(1); return 0; }"
    ordinary = run(compiler, "--literal-code", source, "--emit", "mir", unused=True)
    suppressed = run(compiler, "--literal-code", source, "--emit", "mir")
    check(ordinary.returncode == 0 and suppressed.returncode == 0 and ordinary.stdout == suppressed.stdout,
          f"{ordinary.stderr.decode()}\n{suppressed.stderr.decode()}")


def editor_options(compiler: Path, root: Path) -> None:
    path = root / "sample.aoo"
    source = "module example;\npublic void f(u8 width) {}\nu8 counter = 0;"
    path.write_text(source, encoding="utf-8")
    args = [path.name, "--no-std", "--no-warning", "all", "--warning", "unused.declaration", "--warnings-as-errors"]
    with server(compiler, root, [{"name": "sample", "arguments": args}], unused=True) as client:
        client.open(path, source)
        items = client.diagnostics(path)
        check(len(items) == 2 and all(issue["code"] == "unused.declaration" and issue["severity"] == 2
                                     and issue.get("tags") == [1] for issue in items), repr(items))
        active = client.request("aoo/programs", uri=path.as_uri(), forRun=True)["arguments"]
        for option in ("--no-warning", "--warning", "--warnings-as-errors"):
            check(option in active, repr(active))
    with server(compiler, root, unused=True) as client:
        client.open(path, source)
        issues = [issue for issue in client.diagnostics(path) if issue["code"].startswith("unused.")]
        check([issue["code"] for issue in issues] == ["unused.parameter", "unused.declaration"], repr(issues))


def actions(client: Client, path: Path, issue: Message) -> list[Message]:
    return client.request("textDocument/codeAction", textDocument={"uri": path.as_uri()}, range=issue["range"],
                          context={"diagnostics": [issue]})


def apply(source: str, action: Message, path: Path) -> str:
    change, = action["edit"]["documentChanges"]
    check(change["textDocument"]["uri"] == path.as_uri(), repr(change))
    lines = source.splitlines(keepends=True)

    def offset(point: Message) -> int:
        return sum(map(len, lines[:point["line"]])) + int(point["character"])

    edits = [(offset(edit["range"]["start"]), offset(edit["range"]["end"]), edit["newText"]) for edit in change["edits"]]
    for begin, end, replacement in reversed(edits):
        source = source[:begin] + replacement + source[end:]
    return source


def editor_fixes(compiler: Path, root: Path) -> None:
    lib = root / "library.aoo"
    lib.write_text("module lib; export u8 kept() => 1; export u8 unused() => 2; export u8 hidden() => 3; "
                   "export trait Check { u8 see(self, u8 value); }",
                   encoding="utf-8")
    path = root / "sample.aoo"
    source = """import lib:{hidden as void, kept as selected, *};
import lib:unused;
type Pair { public u8 value; }
void use(u8 width) {}
i32 main() {
    auto {value} = Pair {value = selected()};
    use(width := 2);
    return 0;
}
"""
    path.write_text(source, encoding="utf-8")
    with server(compiler, root, [{"name": "fixes", "arguments": [path.name, lib.name, "--no-std"]}], unused=True) as client:
        client.open(path, source)
        issues = client.diagnostics(path)
        wildcard = next(issue for issue in issues if issue["code"] == "unused.import" and "\x60*\x60" in issue["message"])
        fixes = actions(client, path, wildcard)
        single = next(fix for fix in fixes if fix["isPreferred"])
        amended = apply(source, single, path)
        check("import lib:kept as selected;" in amended and "as void" not in amended, amended)
        bulk = next(fix for fix in fixes if fix["title"] == "Remove all unused imports")
        amended = apply(source, bulk, path)
        check("import lib:unused;" not in amended, amended)
        variable = next(issue for issue in issues if issue["code"] == "unused.variable")
        fix, = actions(client, path, variable)
        changed = apply(source, fix, path)
        check("auto {_value = value}" in changed, changed)
        parameter = next(issue for issue in issues if issue["code"] == "unused.parameter")
        fix, = actions(client, path, parameter)
        changed = apply(source, fix, path)
        check("u8 _width)" in changed and "use(_width := 2)" in changed, changed)
        client.edit(path, 2, amended)
        check(not any(issue["severity"] == 1 or issue["code"] == "unused.import" for issue in client.diagnostics(path, 2)), amended)

        alias_source = """import lib:{unused as old, *};
u8 unused = 0;
i32 main() => (kept() + unused) as i32;
"""
        client.edit(path, 3, alias_source)
        alias_issue = next(issue for issue in client.diagnostics(path, 3) if issue["code"] == "unused.import")
        alias_fix = next(fix for fix in actions(client, path, alias_issue) if fix["isPreferred"])
        changed = apply(alias_source, alias_fix, path)
        check("import lib:{unused as void, *};" in changed, changed)
        client.edit(path, 4, changed)
        check(not client.diagnostics(path, 4), changed)

        missing = """trait Render<type T> {
    T render(self);
    u8 size(self);
    U identity<type U>(self, U value);
    T op+(self, T value);
    u8 fallback(self) => 1;
}
type Box {}
trait Render<u8> in Box {}
enum Color { Red, Green(u8), Blue }
u8 colorValue(Color color) => match color { Red => 1; };
i32 main() => colorValue(Red) as i32;
"""
        client.edit(path, 5, missing)
        issues = client.diagnostics(path, 5)
        incomplete = next(issue for issue in issues if issue["code"] == "type.match-exhaustive")
        match_fix, = actions(client, path, incomplete)
        changed = apply(missing, match_fix, path)
        check(changed.index("Green {...}") < changed.index("Blue {...}"), changed)
        requirement = next(issue for issue in issues if issue["code"] == "type.trait-required")
        trait_fix, = actions(client, path, requirement)
        changed = apply(changed, trait_fix, path)
        check("u8 render(self) {...}" in changed and "u8 size(self) {...}" in changed
              and "U identity<type U>(self, U value) {...}" in changed and "u8 op+(self, u8 value) {...}" in changed
              and changed.count("fallback(") == 1, changed)
        client.edit(path, 6, changed)
        errors = [issue["code"] for issue in client.diagnostics(path, 6) if issue["severity"] == 1]
        check(errors and set(errors) == {"parse.hole"}, repr(errors))

        shadowing = """import lib:Check;
type Box {}
u8 value = 0;
trait Check in Box {}
i32 main() => value as i32;
"""
        client.edit(path, 7, shadowing)
        issue = next(issue for issue in client.diagnostics(path, 7) if issue["code"] == "type.trait-required")
        fix, = actions(client, path, issue)
        changed = apply(shadowing, fix, path)
        check("u8 see(self, u8 _value) {...}" in changed, changed)
        client.edit(path, 8, changed)
        errors = [issue["code"] for issue in client.diagnostics(path, 8) if issue["severity"] == 1]
        check(errors == ["parse.hole"], repr(errors))

        body = "i32 main() => 0;"
        for version, branch in enumerate(("unused", "*"), start=9):
            source = f"import lib:{{{branch}}};\n{body}"
            client.edit(path, version, source)
            issues = client.diagnostics(path, version)
            check([issue["code"] for issue in issues] == ["unused.import"], repr(issues))
            preferred, = [fix for fix in actions(client, path, issues[0]) if fix["isPreferred"]]
            check(apply(source, preferred, path) == body, repr(preferred))


def generic_trait_fixes(compiler: Path, root: Path) -> None:
    path = root / "trait-fixes.aoo"
    path.write_text("i32 main() => 0;", encoding="utf-8")
    get = "trait Get<type U> { U take(self, U* p); }\n"
    record = "type A<type T> { public T t; }\n"
    one = "i32 main() { A<u8> _x = {t = 1}; return 0; }\n"
    two = one.replace("return 0;", "A<u16> _y = {t = 2}; return 0;")
    generic = get + record + "trait Get<T> in A<type T> {}\n"
    independent = record + "trait Size<type U> { u8 size(self); }\ntrait Size<T> in A<type T> {}\n"
    cases = (
        (generic + one, ("take",), None),
        (generic + two, ("take",), None),
        (get + "type A<type T> { public T t; trait Get<T> {} }\n" + one, ("take",), None),
        (record + "trait Twin { type(self) twin(self); }\ntrait Twin in A<type T> {}\n" + one, ("twin",), None),
        (get + record + "trait Get<u8> in A<u8> {}\n" + one, ("take",), "u8 take(self, u8* p)"),
        (get + "type Plain {}\ntrait Get<u16> in Plain {}\n", ("take",), "u16 take(self, u16* p)"),
        (independent + one, ("size",), "u8 size(self)"),
        (independent + two, ("size",), "u8 size(self)"),
        (generic.replace("U take(self, U* p);", "U take(self, U* p); u8 size(self);") + one, ("size", "take"), None),
    )
    with server(compiler, root, [{"name": "trait fixes", "arguments": [path.name, "--no-std"]}], unused=True) as client:
        client.open(path, path.read_text(encoding="utf-8"))
        client.diagnostics(path)
        version = 1
        for source, methods, stub in cases:
            version += 1
            client.edit(path, version, source)
            errors = [issue for issue in client.diagnostics(path, version) if issue["severity"] == 1]
            messages = [f"The required method `{method}` is missing." for method in methods]
            check(sorted(issue["message"] for issue in errors) == sorted(messages)
                  and all(issue["code"] == "type.trait-required" for issue in errors), repr(errors))
            for issue in errors:
                fixes = actions(client, path, issue)
                check(len(fixes) == (stub is not None), f"{source}\n{fixes!r}")
            if stub is None:
                continue
            changed = apply(source, fixes[0], path)
            check(f"{stub} {{...}}" in changed, changed)
            variants = [changed]
            if one in changed:
                variants.append(changed.replace(one, two))
            for variant in variants:
                version += 1
                client.edit(path, version, variant)
                errors = [issue["code"] for issue in client.diagnostics(path, version) if issue["severity"] == 1]
                check(errors == ["parse.hole"], f"{variant}\n{errors!r}")


def destruction(compiler: Path, root: Path) -> None:
    path = root / "destruction.aoo"
    source = """import std:io:print;
type Guard {
    public u8 value;
    ~self { print(self.value); }
}
void ordinary() {
    Guard outer = {value = 1};
    Guard inner = {value = 2};
} // ordinary
void early() {
    Guard first = {value = 3};
    Guard second = {value = 4};
    return; // early
}
void looping() {
    for (u8! i = 0; i < 2; i++) {
        Guard item = {value = i + 5};
        if (i == 0) continue; // continuing
        break; // breaking
    }
}
u8*? absent() => void;
u8*? handling() {
    Guard kept = {value = 7};
    u8* item = absent() else return auto; // handler
    return item;
}
void expression(~Guard argument) => print("|"); // expression
void normalLoop() {
    for (Guard! lifetime = {value = 9}; lifetime.value < 10; lifetime.value++) {
        Guard each = {value = 0};
    } // loop end
}
type Pair { public Guard left; public Guard right; }
void take(~Guard item) {}
void partial() {
    Pair pair = {left = Guard {value = 1}, right = Guard {value = 2}};
    take(~pair.left);
} // partial
void _generic<type T>(~T item) {} // generic
i32 main() {
    ordinary(); print("|");
    early(); print("|");
    looping(); print("|");
    handling(); print("|");
    expression({value = 8}); print("|");
    normalLoop(); print("|");
    partial();
    return 0;
}
"""
    path.write_text(source, encoding="utf-8")
    image = root / "destruction.exe"
    compiled = check_process.run([compiler, path, "-o", image], capture_output=True, timeout=120, cwd=root, check=False)
    check(compiled.returncode == 0 and not compiled.stderr, compiled.stderr.decode())
    native = check_process.run([image], capture_output=True, timeout=10, cwd=root, check=True)
    check(native.stdout == b"21|43|56|7||8|010|12", repr(native.stdout))
    with server(compiler, root, [{"name": "destruction", "arguments": [path.name]}], unused=True) as client:
        client.open(path, source)
        for marker, token, names in (
            ("ordinary", "}", ["inner", "outer"]), ("early", "return", ["second", "first"]),
            ("continuing", "continue", ["item"]), ("breaking", "break", ["item"]),
            ("handler", "return", ["kept"]), ("expression", "=>", ["argument"]),
            ("loop end", "}", ["each", "lifetime"]), ("partial", "}", ["pair.right"]),
        ):
            line, text = next((i, line) for i, line in enumerate(source.splitlines()) if line.endswith("// " + marker))
            hover = client.request("textDocument/hover", textDocument={"uri": path.as_uri()},
                                   position={"line": line, "character": text.index(token)})
            check(hover is not None, f"{marker}: missing destruction hover")
            shown = re.findall(r"~([\w.]+); // Guard", hover["contents"]["value"])
            check(shown == names, f"{marker}: {shown!r}, expected {names!r}")
            if marker == "loop end":
                check("// After each iteration" in hover["contents"]["value"] and "// At loop exit" in hover["contents"]["value"], repr(hover))
        line, text = next((i, line) for i, line in enumerate(source.splitlines()) if line.endswith("// generic"))
        hover = client.request("textDocument/hover", textDocument={"uri": path.as_uri()},
                               position={"line": line, "character": text.index("}")})
        check(hover is not None and "~item; // T" in hover["contents"]["value"], repr(hover))


def destruction_in_open_files(compiler: Path, root: Path) -> None:
    ordinary = root / "ordinary.aoo"
    generic = root / "generic.aoo"
    sources = {
        ordinary: "type _Guard { ~self {} }\nvoid _ordinary(~_Guard guard) {}",
        generic: "void _generic<type T>(~T item) {}",
    }
    for path, source in sources.items():
        path.write_text(source, encoding="utf-8")
    with server(compiler, root, [{"name": "destruction", "arguments": [ordinary.name, generic.name, "--no-std"]}], unused=True) as client:
        for path, source in sources.items():
            client.open(path, source)
        for path, expected in ((ordinary, "~guard; // _Guard"), (generic, "~item; // T")):
            lines = sources[path].splitlines()
            hover = client.request("textDocument/hover", textDocument={"uri": path.as_uri()},
                                   position={"line": len(lines) - 1, "character": lines[-1].index("}")})
            check(hover is not None and expected in hover["contents"]["value"], repr(hover))

    standard = Path(__file__).resolve().parents[1] / "std/text/string.aoo"
    source = standard.read_text(encoding="utf-8") + "\nvoid _hoverProbe(~String text) {}"
    with server(compiler, root, [{"name": "standard library", "arguments": [str(standard)]}], unused=True) as client:
        client.open(standard, source)
        errors = [issue for issue in client.diagnostics(standard) if issue["severity"] == 1]
        check(not errors, repr(errors))
        lines = source.splitlines()
        hover = client.request("textDocument/hover", textDocument={"uri": standard.as_uri()},
                               position={"line": len(lines) - 1, "character": lines[-1].index("}")})
        check(hover is not None and "~text; // std:text:String" in hover["contents"]["value"], repr(hover))


def generic_destruction_hovers(compiler: Path, root: Path) -> None:
    path = root / "generic-destruction.aoo"
    source = """type G { public u8 v; ~self {} }
type Pair<type T> { public T a; public T b; }
type Box<type T> {
    public T item;
    ~self { G g = {v = 1}; } // box
}
void _packed<type T, type... Ts>(~T first, ~Ts... rest, ~G last) {
    G g = {v = 1};
} // packed
void _split<type T>(~Pair<T> p) { auto {a, b} = p; } // split
void _plain(~G... rest) {} // plain
void _take(~G value) {}
void _partial(~G... rest) { _take(~rest[0]); } // partial
void _conditional<type T>(~G... rest) {
    if T == u8 { _take(~rest[0]); }
} // mixed
void _noInstance<type T, type... Ts>(~T first, ~Ts... rest, ~G last) {
    G g = {v = 1};
} // no instance
i32 main() {
    Box<u8> _one = {item = 1};
    Box<u16> _two = {item = 2};
    _packed(G {v = 1}, G {v = 2}, last := G {v = 3});
    _split(Pair<G> {a = {v = 1}, b = {v = 2}});
    _plain(G {v = 1});
    _partial(G {v = 1}, G {v = 2});
    _conditional<u8>(G {v = 1}, G {v = 2});
    _conditional<u16>(G {v = 1}, G {v = 2});
    return 0;
}
"""
    path.write_text(source, encoding="utf-8")
    with server(compiler, root, [{"name": "destruction", "arguments": [path.name, "--no-std"]}], unused=True) as client:
        client.open(path, source)
        errors = [issue for issue in client.diagnostics(path) if issue["severity"] == 1]
        check(not errors, repr(errors))
        for marker, expected in (
            ("box", ["~g; // G", "~self; // Box<T>"]),
            ("packed", ["~g; // G", "~last; // G", "~rest; // Ts...", "~first; // T"]),
            ("split", ["~b;", "~a;", "~p; // Pair<T>"]),
            ("plain", ["~rest; // G..."]),
            ("partial", ["~rest[1]; // G"]),
            ("mixed", ["~rest[1]; // G", "~rest[0]; // G"]),
            ("no instance", ["~g; // G", "~last; // G", "~first; // T"]),
        ):
            line, text = next((i, line) for i, line in enumerate(source.splitlines()) if line.endswith("// " + marker))
            info = client.request("textDocument/hover", textDocument={"uri": path.as_uri()},
                                  position={"line": line, "character": text.rindex("}")})
            check(info is not None, marker)
            contents = info["contents"]["value"]
            shown = [row for row in contents.splitlines() if row.startswith("~")]
            check("deferred" not in contents and shown == expected, f"{marker}: {shown!r}")


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    compiler = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    checks.run(isolated(test, compiler) for test in (
        binding_rules, operators_and_packs, pack_iteration, discarded_colons, parameterized_destruction,
        warning_options, shipped_standard_library, mir_unchanged, editor_options, editor_fixes, generic_trait_fixes,
        destruction, destruction_in_open_files, generic_destruction_hovers,
    ))
    checks.finish()


if __name__ == "__main__":
    main()