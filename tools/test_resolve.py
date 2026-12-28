"""Check scope lifetimes, declaration identity and the names dump."""

import argparse
from pathlib import Path
from typing import NotRequired, TypedDict, cast

from check_runner import CheckRunner, add_jobs, isolated, task
from stage_schema import records
from test_frontend import check, diagnostics, run
from test_modules import write

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = ROOT / "tests" / "program"
STD = ROOT / "tools" / "fixtures" / "std"


class Options(argparse.Namespace):
    executable: Path
    jobs: int


class Binding(TypedDict):
    fileID: int
    begin: int
    end: int


class Declaration(TypedDict):
    fileID: int
    index: int
    declarator: int
    file: NotRequired[str]
    line: NotRequired[int]
    column: NotRequired[int]


class Use(TypedDict):
    name: str | None
    begin: int
    end: int
    status: str
    kind: NotRequired[str]
    binding: NotRequired[Binding]
    declaration: NotRequired[Declaration]
    outsideLambda: NotRequired[Binding]
    reflectionNamespace: NotRequired[str]
    reflectionKind: NotRequired[str]


class Dump(TypedDict):
    file: str
    fileID: int
    uses: list[Use]


def names(executable: Path, source: str, *args: str | Path, errors: tuple[str, ...] = ()) -> list[Dump]:
    result = run(executable, "--emit", "names", "--literal-code", source, *args)
    actual = [row[-1] for row in diagnostics(result)]
    check(actual == list(errors), f"{source}: expected {errors}, got {result.stderr.decode()}")
    files = [cast(Dump, row) for row in records("names", result.stdout)]
    data = source.encode()
    for use in files[0]["uses"]:
        name = use["name"]
        if name is not None:
            check(data[use["begin"]:use["end"]].decode() == name, f"wrong use range for {use}")
    return files


def uses(file: Dump, name: str | None) -> list[Use]:
    return [use for use in file["uses"] if use["name"] == name]


def binding(use: Use) -> Binding:
    assert "binding" in use, f"missing binding site: {use}"
    return use["binding"]


def kinds(file: Dump, name: str | None) -> list[str]:
    return [use.get("kind", use["status"]) for use in uses(file, name)]


def check_scopes(executable: Path) -> None:
    source = """void f(u8 p) {
        before; u8 before = before; before;
        { u8 inner = p; inner; } inner;
        for (u8 i = 0; i < 3; i += 1) { i; } i;
        for auto item in item { item; } item;
        if (auto ok = p) { ok; } else { ok; } ok;
        auto [a, void, b] = p; a; b;
        auto fn = [p, u8 n = before] u8 (u8 arg) { p; n; arg; before; };
        auto anon = [] u8 (u8 p) => p;
    }"""
    file = names(executable, source)[0]
    expected = {
        "before": ["none", "none", "variable", "variable", "none"],
        "inner": ["variable", "none"], "i": ["variable", "variable", "variable", "none"],
        "item": ["none", "loop-variable", "none"], "ok": ["unwrap", "none", "none"],
        "a": ["destructuring"], "b": ["destructuring"], "n": ["capture"], "arg": ["parameter"],
    }
    for name, want in expected.items():
        check(kinds(file, name) == want, f"{name}: {kinds(file, name)} != {want}")
    unpack = names(executable, "void f(u8 owner, u8 account) { auto {o = owner, count} = account; o; owner; count; }")[0]
    check(kinds(unpack, "o") == ["destructuring"] and kinds(unpack, "count") == ["destructuring"]
          and kinds(unpack, "owner") == ["parameter"], "a source field was treated as a lexical binding")
    names(executable, "void f(u8 a) { auto {x = owner, owner} = a; }", errors=("resolve.duplicate-destructuring-field",))
    hidden = uses(file, "before")[-1]
    check(hidden.get("outsideLambda") == binding(uses(file, "before")[2]), "uncaptured outer binding was lost")
    alias = names(executable, "void f() { type A = A; A x = 0; auto g = [] u8 () { A y = 0; }; }")[0]
    check(kinds(alias, "A") == ["none", "alias", "alias"], "block alias lifetime is incorrect")
    parametric = names(executable, "T first<type T> = 0, second<type T> = 0;")[0]
    targets = [binding(use)["begin"] for use in uses(parametric, "T")]
    check(len(targets) == len(set(targets)) == 2, "shared type syntax lost a declarator's own parameter")
    captured = [u for u in uses(file, "p") if u["begin"] >= source.index("[p,")]
    check([u.get("kind") for u in captured] == ["parameter", "capture", "parameter"], "wrong capture environment")
    check(binding(captured[0])["begin"] == source.index("p)") and
          binding(captured[1])["begin"] == source.index("[p,") + 1, "capture identity changed")
    file = names(executable, "enum E { A(u8), B(u8) } void f(E s) { match s { A(x) | B(x) => x; }; x; }")[0]
    check(kinds(file, "x") == ["match-payload", "none"], "match binding escaped its arm")
    names(executable, "void f(u8 s) { match s { A(x) | B(y) => x; }; }", errors=("resolve.pattern-bindings",))
    names(executable, "void f(u8 x) { auto g = [x] u8 (u8 x) => x; }", errors=("resolve.shadowing",))
    names(executable, "void f() { auto g = [missing] u8 () => 0; }", errors=("resolve.capture",))
    names(executable, "void f() { 'again: for { 'again: for {} } }", errors=("resolve.label-shadowing",))
    names(executable, "void f() { 'a: for { auto g = [] void () { break 'a; }; } }", errors=("resolve.unknown-label",))
    names(executable, "void f(u8 outer) { if true { u8 outer = 1; } }", errors=("resolve.shadowing",))
    file = names(executable, "type Box<type T> { T value; T get(self) => self.value; }")[0]
    check(kinds(file, "self") == ["receiver"] and kinds(file, "T") == ["comptime-parameter"] * 2,
          "receiver or enclosing type parameter missing")


def check_paths(executable: Path, root: Path) -> None:
    lib = write(root, "lib.aoo", "module pkg:lib; export type Box { u8 x; } export u8 value = 1; u8 hidden = 2;")
    facade = write(root, "facade.aoo", "module pub; export pkg:lib:*;")
    src = """import module pkg as m; import pub:Box as B;
        void f<type T, type... Ts>(B b) {
            m:lib:Box; B:x:offset; b:x; (*b):new; b.x; b.(value); T:type:size; Ts[0]; Unknown;
        }"""
    file = names(executable, src, lib, facade)[0]
    direct = uses(file, "Box")[-1]
    alias = uses(file, "B")[0]
    assert "declaration" in direct and "declaration" in alias
    check(direct["declaration"] == alias["declaration"] and direct["declaration"]["fileID"] == 1,
          "alias and module path lost the original declaration")
    check(kinds(file, "x") == ["field", "type-dependent", "member"], "value and declaration paths confused")
    check(kinds(file, None) == ["member-handle", "pack-element"], "missing deferred operation")
    check(kinds(file, "offset") == ["reflection"] and kinds(file, "size") == ["reflection"], "reflection resolved early")
    check(kinds(file, "Unknown") == ["none"], "bare names need the expected enum type")
    names(executable, "import module pkg; void f() { pkg:lib:hidden; }", lib, errors=("resolve.path-item",))
    names(executable, "import module pkg:lib; void f() { pkg:lib:Box; }", lib, errors=("resolve.path-start",))
    names(executable, "import absent:Box; void f() { Box:x; }", errors=("resolve.unknown-module",))
    names(executable, "import pkg:lib:Box as B; void f() { B:x:another; }", lib, errors=("resolve.member-path",))
    names(executable, "type X {} void f() { X:missing; }", errors=("resolve.type-member",))
    names(executable, "type X {...} void f() { X:missing; }", errors=("parse.hole",))
    names(executable, 'void f() { "C":strlen(); }', errors=("resolve.c-path",))
    collision = "import pub:Box as Alias;\nvoid f() { u8 Alias = 1; }"
    result = run(executable, "--literal-code", collision, lib, facade)
    check([d[-1] for d in diagnostics(result)] == ["resolve.shadowing"], "missing shadowing error")
    check(b"Previous binding at <literal-code>:1:19." in result.stderr, "diagnostic lost the import alias site")
    out = root / "names.jsonl"
    result = run(executable, "--emit", f"names={out}", lib, facade)
    check(not result.returncode and not result.stdout and len(records("names", out.read_bytes())) == 2, "names dump file failed")


def check_ambiguous_paths(executable: Path, root: Path) -> None:
    app = PROGRAM / "paths-2.aoo"
    stats = PROGRAM / "paths-3.aoo"
    secret = PROGRAM / "paths-4.aoo"
    src = """import module app as m;
type Bad = m:stats;
void f() { m:stats:missing; }
"""
    file = names(executable, src, app, stats, errors=("resolve.ambiguous-path",) * 2)[0]
    check(kinds(file, "stats") == ["error", "error"] and kinds(file, "missing") == ["error"],
          "an ambiguous path segment must stop both type and expression lookup")
    result = run(executable, "--literal-code", src, app, stats)
    positions = [(line, column) for _, line, column, _, _, _ in diagnostics(result)]
    check(positions == [(2, 14), (3, 14)], "ambiguity must point at the conflicting segment")

    src = "module app; import module app as m; void f() { m:secret:value; }"
    file = names(executable, src, app, secret)[0]
    check(kinds(file, "value") == ["VariableDecl"], "another file's private name conflicted with a submodule")
    src = ("import module app; import app:stats as counter; import module app:stats as flags; "
           "void f() { counter:get(); flags:get(); app:secret:value; }")
    file = names(executable, src, app, stats, secret)[0]
    check(kinds(file, "get") == ["type-dependent", "FunctionDecl"] and kinds(file, "value") == ["VariableDecl"],
          "explicit imports or private declaration visibility changed")

    linked = write(root, "linked.aoo", "module linked; export app:stats;")
    child = write(root, "child.aoo", "module linked:stats; export type Tag = u16;")
    names(executable, "import module linked; type Bad = linked:stats:Tag;", app, linked, child,
          errors=("resolve.ambiguous-path",))
    names(executable, "module linked; import module linked as m; public type stats = u8; "
          "enum E as m:stats:Tag { X } enum E as u8 {}", child, errors=("resolve.ambiguous-path",))


# These annotated errors require type, ownership or comptime checking.
DEFERRED: dict[str, tuple[str, ...]] = {
    "global_variables.aoo": ("u64 computed =", "String banner =", "u64 counted =", "limit = 10;", "active = &local;",
                             "Config moved =", "~requests; // Error: Global", "bool same =", "usize where =", "u8* past =",
                             "u8* pastPath =", "usize dropped =", "Registry copied ="),
    "paths-1.aoo": ("container:String.new", "a:len();", "p:new("),
    "standard_library-2.aoo": ("it();",),
    "standard_library-3.aoo": ("it();",),
}


def standard_fixtures(file: Path) -> list[Path]:
    if file.parent == ROOT / "tests" / "program" and file.stem.startswith("standard_library-"):
        return sorted(path for path in STD.glob("*.aoo") if path.name != "iterator.aoo")
    return [STD]


def module_fixtures(root: Path) -> Path:
    fixtures = root / "modules"
    write(fixtures, "flat.aoo", "module geo:flat; export type Point {} export void area() {}")
    write(fixtures, "solid.aoo", "module geo:solid; export type Point {} export void volume() {}")
    write(fixtures, "geo.aoo", "module geo; export geo:flat:Point;")
    write(fixtures, "path.aoo", "module path; export u8 item1 = 1, item2 = 2;")
    write(fixtures, "one.aoo", "module path:module1; export u8 item3 = 3, item4 = 4;")
    write(fixtures, "two.aoo", "module path:module1:module2;")
    write(fixtures, "three.aoo", "module path:module1:module3;")
    return fixtures


def check_design(executable: Path, root: Path) -> None:
    fixtures = module_fixtures(root)
    checked = deferred = 0
    for file in sorted(PROGRAM.glob("*.aoo")):
        inputs = [file]
        group = file.stem.partition("-")[0]
        if group in {"paths", "re_exports", "export_facade", "top_level_visibility"}:
            inputs.extend(p for p in sorted(PROGRAM.glob(f"{group}-*.aoo")) if p != file)
        if group == "top_level_if":
            inputs.append(ROOT / "tools/fixtures/top_level_if.h")
        result = run(executable, "--emit", "mir", *inputs, "--no-std", *standard_fixtures(file), fixtures)
        families = ("resolve.", "parse.", "type.", "own.") if group in {"top_level_visibility", "export_facade", "scopes"} else ("resolve.", "parse.")
        errors = {line for path, line, _, _, _, code in diagnostics(result)
                  if Path(path) == file and code.startswith(families) and code != "parse.hole"}
        seen: set[str] = set()
        for number, line in enumerate(file.read_text(encoding="utf-8").splitlines(), 1):
            if "// Error" in line:
                reason = next((s for s in DEFERRED.get(file.name, ()) if line.strip().startswith(s)), None)
                if reason is not None:
                    seen.add(reason)
                    deferred += 1
                    check(number not in errors, f"{file.name}:{number}: stale deferral")
                    continue
                check(number in errors, f"{file.name}:{number}: missing diagnostic")
            elif "// OK" in line:
                check(number not in errors, f"{file.name}:{number}: unexpected diagnostic")
            else:
                continue
            checked += 1
        check(seen == set(DEFERRED.get(file.name, ())), f"{file.name}: unmatched deferral")
    print(f"Verified {checked} annotated lines in tests/program, with {deferred} deferred to later stages.")


def check_c_headers(executable: Path, root: Path) -> None:
    inner = write(root, "声明.h", "typedef int Count;\nint match(Count);\nlong double precise(void);")
    header = write(root, "api.h", '#include "声明.h"')
    api = write(root, "api.aoo", 'module api; export "C":match_;')
    peer = write(root, "peer.aoo", 'module peer; import "C":match_ as direct; import api:match_ as forwarded; '
                 "export i32 answer() => direct(forwarded(0));")
    expect_source = 'import "C":match_ as local; import api:match_ as published; i32 f() => local(published(1));'
    rows = names(executable, expect_source, api, peer, header)
    references = [item["declaration"] for row in rows for item in row["uses"]
                  if item["name"] in {"local", "published", "forwarded", "direct", "match_"} and "declaration" in item]
    check(len(references) >= 8 and all(Path(d.get("file", "")) == inner and d.get("line") == 2
                                      and d.get("column") == 5 for d in references), f"wrong C declaration origin: {references}")
    invalid = run(executable, header, "--literal-code", 'import "C":precise;')
    check([d[-1] for d in diagnostics(invalid)] == ["resolve.c-type"]
          and f"{inner}:3:13" in invalid.stderr.decode(), "unsupported C type lost its header location")
    malformed = write(root, "broken.h", "int ok(void);\nint broken(;) ;")
    invalid = run(executable, malformed, "--literal-code", "module empty;")
    check(invalid.returncode and f"{malformed}:2:" in invalid.stderr.decode(), "Clang error lost its header location")


def check_reflection_names(executable: Path) -> None:
    source = ("type P { public u32 x; } enum E { A } trait Draw {} "
              "usize n = P:type:fields:len; auto f = E:enum:tag_of; "
              "auto s = Draw:trait:name; type Tag = E:enum:TagType;")
    file, = names(executable, source)
    for word, namespace, kind in (("fields", "type", "pack"), ("tag_of", "enum", "function"),
                                  ("name", "trait", "value"), ("TagType", "enum", "type")):
        use, = uses(file, word)
        check(use.get("reflectionNamespace") == namespace and use.get("reflectionKind") == kind
              and "declaration" not in use, repr(use))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    executable = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    checks.run([
        task(check_scopes, executable),
        task(check_reflection_names, executable),
        isolated(check_c_headers, executable),
        isolated(check_paths, executable),
        isolated(check_ambiguous_paths, executable),
        isolated(check_design, executable),
    ])
    checks.finish()
    print("Name resolution and dump probes passed.")


if __name__ == "__main__":
    main()