"""Check program inputs, module bindings and merged declarations through aoo."""

import argparse
import os
import shutil
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated
from stage_schema import records
from test_frontend import check, diagnostic_messages, diagnostics, run


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def write(directory: Path, name: str, source: str) -> Path:
    path = directory / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(source, encoding="utf-8", newline="\n")
    return path


def expect(executable: Path, arguments: list[str | Path], *expected: tuple[str, int, str], shipped_std: bool = False) -> None:
    result = run(executable, "--emit", "names", *arguments, shipped_std=shipped_std)
    actual = [(Path(path).name, line, code) for path, line, _, _, _, code in diagnostics(result)]
    check(sorted(actual) == sorted(expected), f"{arguments}: expected {expected}, got {result.stderr.decode()}")
    check(bool(records("names", result.stdout)), "missing module name records")


def check_inputs(executable: Path, root: Path) -> None:
    lib = root / "files"
    source = write(lib, "deep/stuff.aoo", "module demo:lib; export u8 x = 1;")
    write(lib, "unused.txt", "bad!")
    main = write(root, "main.aoo", "import demo:lib:x; i32 main() => 0;")
    expect(executable, [main, lib, source, source.parent])
    expect(executable, [lib, main, source.parent / ".." / "deep" / source.name])
    expect(executable, [lib, "--literal-code", "import module demo; import demo:lib:x;"])
    for mode in ("token", "cst", "ast"):
        result = run(executable, lib, "--emit", mode, source)
        check(not result.returncode and not result.stderr and bool(result.stdout), "directory-only dump failed")
        single = run(executable, "--emit", mode, source)
        check(records(mode, result.stdout) == records(mode, single.stdout) and result.stdout == single.stdout,
              "duplicate input changed the dump")
    before = source.read_bytes()
    result = run(executable, lib, "--emit", f"cst={source}")
    check(result.returncode == 1 and b"also a source input" in result.stderr and source.read_bytes() == before,
          "dump destination overwrote a discovered source")
    extra = write(root, "extra.aoo", "u8 y = 0;")
    expect(executable, [main, extra, lib], (extra.name, 1, "resolve.root-file"))
    empty = root / "empty"
    empty.mkdir()
    for path, message in ((empty, b"no input"), (root / "absent", b"input")):
        result = run(executable, path)
        check(result.returncode != 0 and message in result.stderr, "invalid directory input succeeded")


def install_compiler(executable: Path, root: Path) -> Path:
    installed = root / "bin" / executable.name
    installed.parent.mkdir(parents=True)
    try:
        os.link(executable, installed)
    except OSError:
        shutil.copyfile(executable, installed)
    return installed


def check_standard_inputs(executable: Path, root: Path) -> None:
    installed = install_compiler(executable, root)
    library = root / "lib/aoo/std"
    write(library, "lib.aoo", 'module std:lib; import "C":hidden; export i32 first() => hidden();')
    write(library, "sub.aoo", "module std:lib:sub; export i32 child() => 1;")
    write(library, "api.h", "int hidden(void);")
    write(library, "targets/x86_64-windows-msvc/os.aoo", "module std:os; export i32 os() => 2;")
    write(library, "targets/aarch64-linux/os.aoo", "module std:os; export i32 os() => 3;")
    public = write(root, "public.h", "typedef struct { int field; } Pair;")
    write(library, "common.aoo", 'module std:api; import "C":Pair; export Pair echo(Pair p) => p;')
    expect(installed, [public, "--literal-code", 'import "C":Pair; import std:api:echo; Pair pass(Pair p) => echo(p);'], shipped_std=True)
    addition = write(root, "addition.aoo", "module std:lib; export i32 second() => 2;")
    expect(installed, [public, addition, "--literal-code", "import std:lib:{first, second}; import std:os:os;"], shipped_std=True)
    expect(installed, [public, "--literal-code", 'import "C":hidden;'], ("<literal-code>", 1, "resolve.c-declaration"), shipped_std=True)
    expect(installed, [public, "--no-std-module", "std:lib", "--no-std-module", "std:os", addition,
                       "--literal-code", "import std:lib:{second, sub:child};"], shipped_std=True)
    expect(installed, ["--no-std", addition, "--literal-code", "import std:lib:first;"],
           ("<literal-code>", 1, "resolve.missing-export"))


def check_c_identity(executable: Path, root: Path) -> None:
    installed = install_compiler(executable, root)
    library = root / "lib/aoo/std"
    public = write(root, "public.h", "struct Item { int value; };\nstruct Opaque;")
    namespace = write(library, "names.h", "int struct_Item(void);")
    std = write(library, "api.aoo", '''module std:api;
export "C":{struct_Item_ as Shared, struct_Opaque as Opaque};
import "C":struct_Item_;
export bool same<type T>() => T == struct_Item_;
export i32 read(struct_Item_* p) => p->value;''')
    common = write(root, "common.aoo", '''module common;
import "C":{struct_Item, struct_Opaque};
import std:api:{Shared, Opaque, same, read};
void verify(struct_Opaque* input, struct_Item* item) {
    #error_if(struct_Item != Shared || struct_Opaque != Opaque, "different C type");
    #error_if(Shared:type:name != "struct_Item", "wrong reflection name");
    bool stillSame = same<struct_Item>();
    i32 n = read(item);
}''')
    main = write(root, "main.aoo", 'import "C":struct_Item; import std:api:read; i32 main() { struct_Item item = {value = 42}; return read(&item); }')
    for args in ((main, common, public), (public, common, main)):
        result = run(installed, "--emit", "mir", *args, shipped_std=True)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
        definitions = records("mir", result.stdout)
        check(bool(definitions), "C re-export and generic identity did not lower")

    namespace.write_text("int struct_Item(void);\nstruct Opaque { int value; };\nstruct Other { int value; };", encoding="utf-8")
    std.write_text('module std:api;\nexport "C":{struct_Opaque as Opaque, struct_Other as Other};', encoding="utf-8")
    main.write_text('''import "C":{struct_Opaque, struct_Item};
import std:api:{Opaque, Other};
#error_if(struct_Opaque == Opaque || struct_Item == Other, "unexpected C type identity");
Opaque* change(struct_Opaque* p) => (p as void*) as Opaque*;''', encoding="utf-8")
    common.write_text('module common;\nimport "C":struct_Item;', encoding="utf-8")
    for args in ((main, common, public), (public, common, main)):
        result = run(installed, "--emit", "mir", *args, shipped_std=True)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    # Completion in a separate header changes the type reached through a field
    # of the same source declaration, so that declaration's translations conflict.
    public.write_text("struct Opaque;\nstruct Item { struct Opaque *value; };", encoding="utf-8")
    namespace.write_text("int struct_Item(void);\nstruct Opaque { int value; };", encoding="utf-8")
    std.write_text('module std:api;\nexport "C":struct_Item_ as Shared;', encoding="utf-8")
    main.write_text("import std:api:Shared; i32 main() => 0;", encoding="utf-8")
    for args in ((main, common, public), (public, common, main)):
        result = run(installed, "--emit", "names", *args, shipped_std=True)
        actual = [code for _, _, _, _, _, code in diagnostics(result)]
        check(result.returncode == 1 and actual == ["resolve.c-translation-conflict"]
              and result.stderr.count(str(public).encode()) == 2, result.stderr.decode())


def check_split_standard_library(executable: Path, root: Path) -> None:
    development = Path(__file__).resolve().parents[1] / "std"
    installed = install_compiler(executable, root)
    library = root / "lib/aoo/std"
    shutil.copytree(development, library)
    code = ('import std:{Hash, Option, Ordered, Tuple, container:Array, text:String, format:Display, io:println, reflection:typeName}; '
            'i32 main() { Array<u8> values = Array<u8>:new(); '
            'usize count = values.len(); Display* item = &count as Display*; '
            'String text = String:fromFormat(f"len={item}"); println(text); '
            'if (String:fromFormat(typeName<u8>()) != "u8") return 3; '
            'Tuple<u64, bool> tuple = [Hash:hash(text, 0), Ordered in String]; '
            'Option<Tuple<u64, bool>> some = Option<Tuple<u64, bool>>:Some(~tuple); '
            'auto result = some else return 1; auto [hash, valid] = result; '
            'return if (valid && hash == Hash:hash(text[..], 0)) 0 else 2; }')
    arguments = ("--emit", "mir", "--literal-code", code)

    for compiler, standard_library in ((executable, development), (installed, library)):
        paths = sorted(standard_library.rglob("*.aoo"))
        ordered_dump: bytes | None = None
        for order in (paths, [*paths, *paths], [], list(reversed(paths))):
            result = run(compiler, *order, *arguments, shipped_std=True)
            check(result.returncode == 0 and not result.stderr, result.stderr.decode(errors="replace"))
            if ordered_dump is None:
                ordered_dump = result.stdout
            elif order == [*paths, *paths]:
                check(result.stdout == ordered_dump, "duplicate explicit standard library files changed MIR")
            bodies = records("mir", result.stdout)
            check(bodies and all(row["complete"] for row in bodies), "split standard library has incomplete MIR")
            check(any(row["function"] == "format_dyn" for row in bodies), "Display lost its default dynamic method")
            files = {Path(str(row["file"])) for row in bodies}
            check({standard_library / path for path in ("container/array.aoo", "text/string.aoo",
                                                         "format/primitives.aoo", "io/print.aoo", "reflection.aoo")} <= files,
                  "standard library did not load the expected split sources")

    replacement = root / "container-replacement"
    shutil.copytree(development / "container", replacement)
    marker = write(replacement, "marker.aoo", "module std:container; export u8 replacementMarker() => 21;")
    use_replacement = ('import std:{Hash, container:{Array, replacementMarker}, text:String}; '
                       'i32 main() { Array<u8>! a = Array<u8>:new(); a.push(replacementMarker()); '
                       'u8 item = a[0]; '
                       'u64 left = Hash:hash(item, 1); if left != Hash:hash(21u64, 1) { return 1; } '
                       'String b = String:new("b"); if b.len() != 1 { return 3; } return (item + replacementMarker()) as i32; }')
    result = run(installed, "--no-std-module", "std:container", *sorted(replacement.glob("*.aoo")), "--emit", "mir",
                 "--literal-code", use_replacement, shipped_std=True)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode(errors="replace"))
    bodies = records("mir", result.stdout)
    check(bodies and all(row["complete"] and Path(str(row["file"])).parent != library / "container" for row in bodies),
          "excluding std:container kept part of the original module")
    check(any(row["function"] == "replacementMarker" and Path(str(row["file"])) == marker for row in bodies),
          "excluding std:container did not select the marked replacement")


def check_imports(executable: Path, root: Path) -> None:
    lib = root / "lib"
    write(lib, "a.aoo", "module pkg; export u8 data = 0, leaf = 1; u8 secret = 2;")
    write(lib, "b.aoo", "module pkg:leaf; export u8 nested = 0;")
    write(lib, "c.aoo", "module pkg:leaf:deep; export u8 value = 0;")
    write(lib, "exports.aoo", 'module api; export pkg:{leaf, data}; export "C":strlen;')
    write(lib, "left.aoo", "module left; export api:*;")
    write(lib, "right.aoo", "module right; export pkg:data; export api:strlen;")
    write(lib, "diamond.aoo", "module diamond; export left:*; export right:*;")
    write(lib, "peer.aoo", "module consumer; import pkg:data as scoped;")
    header = Path(__file__).parent / "fixtures/c-interop.h"
    common: list[str | Path] = [lib, header, "--literal-code"]
    expect(executable, [*common, "module consumer; import module pkg:{leaf as box, leaf:deep as deep}; "
                        "import pkg:{leaf as item, leaf:{nested, deep:value}}; import pkg:*; import diamond:*; "
                        'import right:strlen; import "C":{malloc, free as release}; import pkg:leaf as scoped;'])
    cases = (
        ("import pkg:secret;", "resolve.missing-export"),
        ("import pkg:leaf:deep;", "resolve.missing-export"),
        ("import module pkg:data;", "resolve.unknown-module"),
        ("import pkg:unknown:value;", "resolve.unknown-module"),
        ("import pkg:leaf; import module pkg:leaf;", "resolve.import-conflict"),
        ("import pkg:data as x; import pkg:leaf as x;", "resolve.import-conflict"),
        ("import module pkg:leaf:*; u8 deep = 1;", "resolve.import-conflict"),
        ("import pkg:leaf:deep:*; u8 value = 1;", "resolve.import-conflict"),
        ("import module pkg:*; u8 leaf = 0;", "resolve.import-conflict"),
        ("import pkg:*; u8 data = 0;", "resolve.import-conflict"),
        ('import "C":sys:strlen;', "resolve.c-path"),
    )
    for source, code in cases:
        expect(executable, [*common, source], ("<literal-code>", 1, code))
    expect(executable, [*common, "module api; import pkg:data;"])
    expect(executable, [*common, "import pkg:*; u8 value = 1; import module pkg:leaf as mod;"])
    expect(executable, [*common, "import module pkg:*; u8 pkg = 0;"])
    expect(executable, [*common, "import module pkg:*; u8 deep = 0;"])
    expect(executable, [*common, "import missing:item"], ("<literal-code>", 1, "parse.expected-token"))
    expect(executable, [*common, "enum E {"], ("<literal-code>", 1, "parse.expected-token"))
    broken = write(root, "broken.aoo", "module broken; export u8 u8 = 1;")
    forwarding = write(root, "forward.aoo", "module forward; export broken:*;")
    expect(executable, [broken, forwarding, "--literal-code", "import forward:u8 as recovered;"],
           (broken.name, 1, "parse.builtin-name"))
    for mode in ("token", "cst", "ast"):
        result = run(executable, "--emit", mode, "--literal-code", "import missing:thing;")
        check(result.returncode == 0 and not result.stderr, f"{mode} mixed in resolver diagnostics")


def check_reexports(executable: Path, root: Path) -> None:
    fixtures = Path(__file__).resolve().parents[1] / "tests" / "program"
    ring = sorted(fixtures.glob("re_exports-*.aoo"))
    check(len(ring) == 3, "missing re-export loop fixtures")
    for order in (ring, list(reversed(ring))):
        expect(executable, list(order), (ring[0].name, 4, "resolve.reexport-cycle"),
               (ring[1].name, 4, "resolve.reexport-cycle"))
        result = run(executable, *order)
        check(b"`loop:a` -> `loop:b` -> `loop:a`" in result.stderr and b"`loop:b` -> `loop:a` -> `loop:b`" in result.stderr,
              "re-export errors must identify the loop")
    lib = root / "conflicts"
    write(lib, "a.aoo", "module a; export u8 x = 0;")
    write(lib, "b.aoo", "module b; export u8 x = 0;")
    expect(executable, [lib, "--literal-code", "module app; export a:*;\nexport b:x;"],
           ("<literal-code>", 2, "resolve.duplicate-export"))
    expect(executable, [lib, "--literal-code", "module app; u8 x = 0;\nexport a:x;"],
           ("<literal-code>", 2, "resolve.duplicate-export"))
    expect(executable, [lib, "--literal-code", "module app; export a:*; export a:x;"])
    cycle_a = write(root, "cycle_a.aoo", "module ca; export u8 x = 1;\nexport cb:*;")
    cycle_b = write(root, "cycle_b.aoo", "module cb; export u8 x = 2;\nexport ca:*;")
    expect(executable, [cycle_a, cycle_b], (cycle_a.name, 2, "resolve.duplicate-export"),
           (cycle_b.name, 2, "resolve.duplicate-export"))
    expect(executable, [lib, "--literal-code", "module app; export a:absent;"],
           ("<literal-code>", 1, "resolve.missing-export"))


def check_own_exports(executable: Path, root: Path) -> None:
    declarations = write(root, "anchor.aoo", """module sample;
public:
type Local {}
type Hidden {}
Hidden publicResult() => {};
private type Private {}
Private originalError() => {};
i32 a = 1, b = 2;
""")
    facade = write(root, "facade.aoo", """module sample;
export module:Next as Final;
export module:Local as Next;
export module:Local;
export module:a;
export module:publicResult as one;
export module:publicResult as two;
export module:originalError;
""")
    consumer = write(root, "consumer.aoo", """module consumer;
import sample:{Final, Next, Local, a};
import sample:b;
""")
    for order in ((declarations, facade, consumer), (consumer, facade, declarations)):
        result = run(executable, "--emit", "mir", *order)
        actual = [(Path(path).name, line, code) for path, line, _, _, _, code in diagnostics(result)]
        check(sorted(actual) == sorted([
            (declarations.name, 7, "type.interface-visibility"),
            (facade.name, 6, "type.interface-visibility"),
            (facade.name, 7, "type.interface-visibility"),
            (consumer.name, 3, "resolve.missing-export"),
        ]), result.stderr.decode())
        check(result.stderr.count(b"Exported declaration at") == 2
              and result.stderr.count(b"Interface declared here at") == 2, result.stderr.decode())
    cycle_a = write(root, "alias_a.aoo", "module aa; export bb:y as x;")
    cycle_b = write(root, "alias_b.aoo", "module bb; export aa:x as y;")
    expect(executable, [cycle_a, cycle_b], (cycle_a.name, 1, "resolve.reexport-cycle"),
           (cycle_b.name, 1, "resolve.reexport-cycle"))
    cycle_a.write_text("module aa; public type Y {} export module:Y as X; export bb:*;", encoding="utf-8")
    cycle_b.write_text("module bb; export aa:*;", encoding="utf-8")
    expect(executable, [cycle_a, cycle_b])
    expect(executable, [cycle_b, cycle_a])
    expect(executable, ["--literal-code", "public:\nmodule after;"], ("<literal-code>", 2, "parse.module-position"))
    expect(executable, ["--literal-code", "export:"], ("<literal-code>", 1, "parse.export-section"))
    doc = run(executable, "--emit", "mir", "--literal-code", "/// Detached.\npublic:\ni32 count = 1;")
    check(doc.returncode == 0 and b":1:1: warning[doc.unattached]" in doc.stderr, doc.stderr.decode())
    library = write(root, "library.aoo", "module lib; export type A {}")
    first = write(root, "first.aoo", "module relay; export lib:A as B;")
    second = write(root, "second.aoo", "module relay; export lib:A as X; export module:X as B;")
    for order in ((library, first, second), (library, second, first)):
        expect(executable, list(order), (second.name, 1, "resolve.duplicate-own-export"))
    expect(executable, ["--literal-code", 'import std:io:{print as say, *}; void use() { say("hi"); }'], shipped_std=True)
    missing = run(executable, "--emit", "mir", "--literal-code",
                  'import std:io:{print as say, *}; void use() { print("hi"); }', shipped_std=True)
    check([(line, code) for _, line, _, _, _, code in diagnostics(missing)] == [(1, "type.unknown-name")], missing.stderr.decode())
    expect(executable, ["--literal-code", "module sample; export std:io:{print as say, eprint as void, *};"], shipped_std=True)
    expect(executable, ["--literal-code", "module sample; export std:io:print as one; export module:one as two;"],
           shipped_std=True)
    for source in (
        "import std:io:{println}; void use() { println(); }",
        "import std:io:{println,}; void use() { println(); }",
        'import std:io:{*}; void use() { print("hi"); println(); }',
        "import std:{io:{println}}; void use() { println(); }",
        "import module std:{io}; void use() { io:println(); }",
    ):
        result = run(executable, "--emit", "mir", "--literal-code", source, shipped_std=True)
        check(result.returncode == 0 and not result.stderr, (source, result.stderr.decode()))
    header = Path(__file__).parent / "fixtures/c-interop.h"
    result = run(executable, header, "--emit", "mir", "--literal-code", 'import "C":{strlen}; void use() { strlen(c"text"); }')
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    single = write(root, "single.aoo", "module single; public u8 item() => 1; export module:{item}; export std:io:{print};")
    result = run(executable, single, "--emit", "mir", "--literal-code",
                 'import single:{item, print}; u8 use() { print("hi"); return item(); }', shipped_std=True)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    for source, code in (
        ("import std:io:{};", "parse.import-list-size"),
        ('import "C":{*};', "parse.c-wildcard"),
        ("export module:{*};", "resolve.wildcard-group"),
        ("export module:{item as renamed, *};", "resolve.wildcard-group"),
        ("import std:io:{print as say, print as void, *};", "resolve.wildcard-duplicate"),
        ("import std:io:print as void;", "resolve.void-alias"),
        ("import std:io:{print as void};", "resolve.void-alias"),
        ("export std:io:print as print;", "resolve.reexport-same-name"),
        ("import std:{io:print as say, *};", "resolve.wildcard-branch"),
        ("import std:io:{print, *};", "resolve.wildcard-branch"),
        ("import std:io:{*, print as say};", "resolve.wildcard-group"),
        ("import std:io:{print as say, *, readLine as get};", "resolve.wildcard-group"),
        ("import std:io:{missing as void, *};", "resolve.missing-export"),
    ):
        expect(executable, ["--literal-code", source], ("<literal-code>", 1, code), shipped_std=True)
    build = write(root, "implementation.aoo", """module traits;
public:
type Visible {}
trait Convert<type T> { T convert(self); }
type Record {}
trait Convert<Visible> in Record { Visible convert(self) => {}; }
export module:Record as ExportedRecord;
export module:Convert;
""")
    result = run(executable, "--emit", "mir", build)
    actual = {(line, kind) for _, line, _, _, _, kind in diagnostics(result)}
    check(actual == {(7, "type.interface-visibility"), (8, "type.interface-visibility")}, result.stderr.decode())


def check_visibility(executable: Path, root: Path) -> None:
    lib = write(root, "visibility.aoo", """module visibility;
public i32 shared() => 11;
private i32 hidden() => 9;
export i32 joined() => module:shared() + hidden();
public type Pair {}
""")
    peer = write(root, "peer_visibility.aoo", """module visibility;
import visibility:*;
i32 use() { return module:shared() + shared(); }
module:Pair pair() => {};
i32 hidden() => 5;
""")
    other = write(root, "other_visibility.aoo", """module other;
import module visibility as lib;
void use() { lib:shared(); }
""")
    child = write(root, "child_visibility.aoo", "module visibility:shared; export i32 member() => 3;")
    result = run(executable, "--emit", "mir", lib, peer, child)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    expect(executable, [lib, other], (other.name, 3, "resolve.path-item"))
    expect(executable, [lib, "--literal-code", "module visibility; import visibility:joined; "
                        "export i32 joined() => 1;"],
           (lib.name, 4, "resolve.duplicate-name"), ("<literal-code>", 1, "resolve.duplicate-name"))
    duplicate = write(root, "duplicate_visibility.aoo", "module visibility; export i32 shared() => 0;")
    consumer = write(root, "consumer_visibility.aoo", "module visibility; i32 use() => module:shared();")
    for order in ((lib, duplicate), (duplicate, lib)):
        result = run(executable, "--emit", "mir", *order, consumer)
        errors = {(Path(path).name, line, column, code) for path, line, column, _, _, code in diagnostics(result)}
        check(errors == {(lib.name, 2, 12, "resolve.duplicate-name"),
                         (duplicate.name, 1, 31, "resolve.duplicate-name")}, result.stderr.decode())
        check(result.stderr.count(b"note: Conflicting declaration at") == 2, result.stderr.decode())
    first_block = write(root, "visibility_fields_a.aoo", "module visible_fields; public type Node { public i32 x; }")
    second_block = write(root, "visibility_fields_b.aoo", "module visible_fields; public type Node { public i32 y; }")
    for order in ((first_block, second_block), (second_block, first_block)):
        expect(executable, list(order), (second_block.name, 1, "resolve.block-fields"))
    scope = write(root, "visibility_scope.aoo", """module scopes;
public type Node {}
trait Existing { u8 method(self); }
trait Existing in Node { u8 method(self) => 1; }
i32 shadowed() => 3;
i32 check(i32 parameter) {
    i32 local = 0;
    Node node {};
    return local + parameter + shadowed() + node.method() as i32;
}
""")
    additions = write(root, "visibility_additions.aoo", """module scopes;
public i32 shadowed() => 7;
public u8 local = 0, parameter = 0;
public trait New { u8 method(self); }
trait New in module:Node { u8 method(self) => 2; }
""")
    failed_trait = write(root, "hidden_trait.aoo", "module scopes; trait New in module:Node {}")
    expect(executable, [scope, additions, failed_trait], (failed_trait.name, 1, "resolve.trait-name"))
    for inputs in ([scope], [scope, additions]):
        checked = run(executable, "--emit", "mir", *inputs)
        check(checked.returncode == 0 and not checked.stderr, checked.stderr.decode())
    expect(executable, [lib, "--literal-code", "module visibility; import visibility:local; public i32 local() => 0;"],
           ("<literal-code>", 1, "resolve.import-conflict"))
    expect(executable, [lib, "--literal-code", "module visibility; import visibility:*; public i32 local() => 0;"])
    expect(executable, [lib, "--literal-code", "module visibility; export visibility:*;"],
           ("<literal-code>", 1, "resolve.reexport-current-module"))
    expect(executable, [lib, "--literal-code", "module visibility; public export \"C\" i32 named() => 0;\n"
                        "private module invalid;\nprivate:\npublic i32 last() => 3;"],
           ("<literal-code>", 1, "parse.top-level-visibility"), ("<literal-code>", 2, "parse.top-level-visibility-context"))
    relay = write(root, "relay_visibility.aoo", "module visibility; export visibility:*;")
    expect(executable, [lib, relay, "--literal-code", "import visibility:shared;"],
           (relay.name, 1, "resolve.reexport-current-module"), ("<literal-code>", 1, "resolve.missing-export"))
    generic_interface = """module visibility;
type Secret {}
public auto key<type T> = Secret {};
public auto genericKey<type T> = T {};
auto item = genericKey<Secret>;
export trait Convert<type T> { T convert(self); }
public type Outer<type T> {}
trait Convert<Secret> in Outer<type T> { Secret convert(self) => {}; }
public type Inner<type T> { trait Convert<Secret> { Secret convert(self) => {}; } }
trait Alias = Convert<Secret>;
export type Concrete {}
trait Alias in Concrete { Secret convert(self) => {}; }
"""
    checked = run(executable, "--emit", "mir", "--literal-code", generic_interface)
    errors = [(line, code) for _, line, _, _, _, code in diagnostics(checked)]
    check(sorted(errors) == [(3, "type.interface-visibility"), (8, "type.interface-visibility"),
                             (9, "type.interface-visibility"), (12, "type.interface-visibility")], checked.stderr.decode())
    global_failure = run(executable, "--emit", "mir", "--literal-code",
                         "module invalid; i32 f() => 2; i32! input = 1; i32 value = f() + input;")
    check(any(row[-1] == "type.global-initializer" for row in diagnostics(global_failure)), global_failure.stderr.decode())


def check_aliases(executable: Path, root: Path) -> None:
    lib = write(root, "alias_library.aoo",
                "module alias_library; usize padding = 1; export type Bytes<usize N> = u8[N + padding]; "
                "export type Box<type T> { public T value; } export type Both = Box;")
    api = write(root, "alias_api.aoo", "module alias_api; export alias_library:{Bytes, Both};")
    user = write(root, "alias_user.aoo",
                 "import alias_api:Bytes as Data; import module alias_api as lib; usize padding = 2; "
                 "i32 main() { Data<padding> bytes = [1, 2, 3]; lib:Both<u8> box {value = bytes[2]}; "
                 "return box.value as i32; }")
    for order in ((lib, api, user), (user, api, lib)):
        result = run(executable, "--emit", "ir", *order)
        check(result.returncode == 0 and not result.stderr and b"define" in result.stdout, result.stderr.decode())


def check_blocks(executable: Path, root: Path) -> None:
    first = write(root, "first.aoo", "module app; export type T { u8 x; } public enum E as u8 { X } "
                  "public type Tag = u8; public trait One {} public trait Two {} public enum F for One { X } public u8 taken = 1;")
    second = write(root, "second.aoo", "module app; import app:{Tag, One}; export type T {} public enum E as Tag {} public enum F for One {}")
    for order in ((first, second), (second, first)):
        expect(executable, list(order))
    source = ("module app;\nexport type T [u8 y;]\npublic enum E as u16 { Y }\npublic enum F for module:Two {}\n"
              "enum Empty {}\npublic u8 taken = 0;\nvoid f() {} void f(u8 x) {}")
    expect(executable, [first, "--literal-code", source],
           ("<literal-code>", 2, "resolve.block-layout"), ("<literal-code>", 2, "resolve.block-fields"),
           ("<literal-code>", 3, "resolve.enum-header"), ("<literal-code>", 3, "resolve.block-variants"),
           ("<literal-code>", 4, "resolve.enum-header"), ("<literal-code>", 5, "resolve.empty-enum"),
           ("<literal-code>", 6, "resolve.duplicate-name"), (first.name, 1, "resolve.duplicate-name"),
           ("<literal-code>", 7, "resolve.duplicate-name"))
    expect(executable, [first, "--literal-code", "module app; public enum E {}"], ("<literal-code>", 1, "resolve.enum-header"))
    expect(executable, [first, "--literal-code", "module app; type T {} enum E { Local }"])
    expect(executable, [first, "--literal-code", "module app; public type T {}"],
           (first.name, 1, "resolve.block-export"), ("<literal-code>", 1, "resolve.block-export"))
    expect(executable, ["--literal-code", "enum E {...} enum E {}"], ("<literal-code>", 1, "parse.hole"))
    old = "trait Named {} enum Sign for Named as u8 { Plus, Minus } i32 next() => 1;"
    result = run(executable, "--emit", "mir", "--literal-code", old)
    check([d[-1] for d in diagnostics(result)] == ["parse.enum-clause-order"]
          and b"`as` before `for`" in result.stderr, result.stderr.decode())
    expect(executable, [first, "--literal-code", "module other; type T [] enum E { Other }"])
    expect(executable, ["--literal-code", "trait A {} trait B {} trait AB = A & B; "
                        "enum E for A & B { X } enum E for B & A {} enum E for AB {}"])
    expect(executable, ["--literal-code", "trait A {} trait B {} trait C {} "
                        "enum E for A & B { X } enum E for A & C {}"], ("<literal-code>", 1, "resolve.enum-header"))
    traits = write(root, "traits.aoo", "module origin; export trait Show {} export type Tag = u8;")
    peer = write(root, "peer.aoo", "module app; import origin:Show as Visible; public enum E as u8 for Visible { X }")
    expect(executable, [traits, peer, "--literal-code",
                        "module app; import module origin as lib; public enum E as lib:Tag for lib:Show {}"])
    expect(executable, ["--literal-code", "void active() if false {} void active() {}"],
           ("<literal-code>", 1, "resolve.duplicate-name"))


def check_top_level_branches(executable: Path, root: Path) -> None:
    dep = write(root, "platform.aoo", "module platform; export i32 number() => 42;")
    source = """if #target:os == Windows {
    if false { #vendor:unroll invalid syntax(); }
    if #build:flag("extra") { import platform:number; }
    else { i32 number() => 1; }
} else { import missing:dependency; }
i32 main() => number();"""
    for options in ([], ["-D", "extra"], ["--flag", "extra"], ["--flag", "extra", "--flag", "extra"]):
        expect(executable, [dep, "--literal-code", source, *options])
    expect(executable, ["--literal-code", "if (if (true) true else false) {}\nif u8 == u8 {}"],
           ("<literal-code>", 1, "parse.top-level-condition"), ("<literal-code>", 2, "parse.top-level-condition"))


def check_foreign_modifiers(executable: Path, root: Path) -> None:
    dep = write(root, "numbers.aoo", "module numbers; export i32 answer() => 42;")
    source = """if true { #vendor:deep:here(import -> []) import numbers:answer; }
else { #vendor:unselected import nonexistent:answer; }
trait Ready { #vendor:ready i32 get(self); }
i32 main() { if (true) #vendor:early return answer(); else #vendor:late return 0; }"""
    result = run(executable, "--no-std", "--emit", "types", dep, "--literal-code", source)
    warnings = [(int(match[2]), message) for match, message in diagnostic_messages(result) if match[7] == "parse.ignored-compiler-identifier"]
    check(result.returncode == 0 and [line for line, _ in warnings] == [1, 3, 4]
          and "#vendor:early" in warnings[2][1], result.stderr.decode())

    result = run(executable, "--no-std", "--emit", "names", "--literal-code",
                 "#aoo:trcae:more i32 missing = 0;\n#volatile:future i32 other = 1;\ni32 main() => 2;")
    errors = [(int(match[2]), match[7], message) for match, message in diagnostic_messages(result)]
    check(result.returncode == 1 and [(line, code) for line, code, _ in errors] == [(1, "parse.compiler-declaration"), (2, "parse.compiler-declaration")]
          and "`#aoo:trcae:more`" in errors[0][2] and "`#volatile:future`" in errors[1][2], result.stderr.decode())

    for source, expected in (
        ("void f() { #vendor:unroll (4) for {} }\ni32 after() => 42;", "parse.expected-token"),
        ("#vendor:broken(4\ni32 after() => 42;", "parse.compiler-modifier-brackets"),
    ):
        result = run(executable, "--no-std", "--emit", "ast", "--literal-code", source)
        check(result.returncode == 1 and any(match[7] == expected for match, _ in diagnostic_messages(result))
              and b'"after"' in result.stdout, result.stderr.decode())

    for condition, expected in (("true", 1), ("false", 0)):
        code = f"void run() {{ if {condition} {{ #vendor:fence(); }} }}"
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", code)
        actual = [match[7] for match, _ in diagnostic_messages(result) if match[7] != "flow.unreachable"]
        check(result.returncode == expected and actual == (["parse.ignored-compiler-identifier", "parse.expected-token"] if expected else []),
              result.stderr.decode())


def check_ignored_code_warnings(executable: Path, root: Path) -> None:
    unreachable = "flow.unreachable"
    ignored = "parse.ignored-compiler-identifier"
    target = "x86_64-windows-msvc"
    sources = (
        ('i32 pageSize() { if #target:os == Windows { return 4096; } else { return 16384; } }', (), ()),
        ('i32 pageSize() { if #target:os == Linux { return 16384; } else { return 4096; } }', (), ()),
        ('i32 f() { if #target:os == Windows { return 1; } return 2; }', (), ()),
        ('bool onWindows = #target:os == Windows; i32 f() { if onWindows { return 1; } else { return 2; } }', (), ()),
        ('i32 f() => if (#build:flag("x")) 1 else 2;', ("--flag", "x"), ()),
        ('i32 f() => if (#build:flag("x")) 1 else 2;', (), ()),
        ('i32 f() => if (#build:option("mode") == "wide") 1 else 2;', ("--option", "mode=wide"), ()),
        ('i32 f() => if (#build:option("mode") == "wide") 1 else 2;', (), ()),
        ('i32 f() { if #build:option("mode")[0] == 119 { return 1; } return 2; }', ("--option", "mode=wide"), ()),
        ('i32 f() { match #target:os { Windows { return 1; } else {} }; return 2; }', (), ()),
        ('i32 f() { for (; #build:flag("absent");) { return 1; } return 2; }', (), ()),
        ('i32 f<type T>(T input) { if #target:os == Windows { return 1; } return 2; } i32 main() => f(1i32);', (), ()),
        ('i32 f() { if false { return 1; } return 2; }', (), (unreachable,)),
        ('i32 f() { if false && #target:os == Windows { return 1; } return 2; }', (), (unreachable,)),
        ('i32 f() { if #target:os == Windows && false { return 1; } return 2; }', (), (unreachable,)),
        ('i32 f() { if #target:os == Windows { return 1; } else { return 2; } return 3; }', (), (unreachable,)),
        ('i32 f() { return 1; return 2; }', (), (unreachable,)),
    )
    for promote in (False, True):
        warnings = ("--warnings-as-errors",) if promote else ()
        severity = "error" if promote else "warning"
        for source, arguments, expected in sources:
            result = run(executable, "--emit", "mir", "--target", target, *warnings, *arguments, "--literal-code", source)
            check(result.returncode == int(bool(expected) and promote)
                  and [(header[6], header[7]) for header, _ in diagnostic_messages(result)] == [(severity, code) for code in expected],
                  (source, target, result.stderr.decode()))

    first = write(root, "a.aoo", "module first;\n#v:repeat(1) u8 a = 1;\n#v:other(2) u8 b = 2;")
    second = write(root, "b.aoo", "module second;\n#v:repeat(3) u8 c = 3;\n#v:repeat(4) u8 d = 4;")
    for flags, severity in (((), "warning"), (("--warnings-as-errors",), "error")):
        expected = [("a.aoo", 2, 1, severity, ignored, "Ignoring the compiler extension `#v:repeat` in 3 places."),
                    ("a.aoo", 3, 1, severity, ignored, "Ignoring the compiler extension `#v:other`.")]
        for _ in range(2):
            result = run(executable, "--emit", "types", *flags, first, second)
            actual = [(Path(h[1]).name, int(h[2]), int(h[3]), h[6], h[7], message) for h, message in diagnostic_messages(result)]
            check(result.returncode == int(severity == "error") and actual == expected, result.stderr.decode())
    result = run(executable, "--emit", "types", "--no-warning", ignored, "--warnings-as-errors", first, second)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def check_ignored_code_uses(executable: Path, root: Path) -> None:
    library = write(root, "dep.aoo", "module dep; export i32 imported() => 1; export i32 unusedImport() => 2;")
    source = '''import dep:{imported, unusedImport};
i32 onlyInExtension() => 42;
i32 unusedFunction() => 42;
i32 compute<type T>(i32 usedParameter, i32 unusedParameter) {
    i32 usedLocal = 1;
    i32 unusedLocal = 2;
    i32 attribute = 3;
    i32 base = 4;
    auto run = [i32 usedCapture = 1, i32 unusedCapture = 2]i32() {
        #v:note(usedCapture, "unusedCapture") return 1;
    };
    #v:note(imported, onlyInExtension, usedParameter, usedLocal, T, base:attribute, "unusedParameter unusedLocal" /* unusedImport unusedFunction */)
    return run();
}
i32 main() => compute<u8>(1, 2);
'''
    result = run(executable, "--emit", "types", "--no-warning", "parse.ignored-compiler-identifier", library,
                 "--literal-code", source, unused=True)
    messages = sorted((h[7], m) for h, m in diagnostic_messages(result))
    expected = sorted((f"unused.{kind}", f"The {kind} `{name}` is never used.") for kind, name in (
        ("import", "unusedImport"), ("declaration", "unusedFunction"), ("parameter", "unusedParameter"),
        ("variable", "unusedLocal"), ("variable", "unusedCapture"), ("variable", "attribute"),
    ))
    check(result.returncode == 0 and messages == expected, result.stderr.decode())


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    executable = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    checks.run([
        isolated(check_inputs, executable),
        isolated(check_standard_inputs, executable, subdir="installed"),
        isolated(check_c_identity, executable, subdir="c-identity"),
        isolated(check_split_standard_library, executable, subdir="split"),
        isolated(check_imports, executable),
        isolated(check_reexports, executable),
        isolated(check_own_exports, executable),
        isolated(check_blocks, executable),
        isolated(check_visibility, executable),
        isolated(check_aliases, executable),
        isolated(check_top_level_branches, executable),
        isolated(check_foreign_modifiers, executable),
        isolated(check_ignored_code_warnings, executable),
        isolated(check_ignored_code_uses, executable),
    ])
    checks.finish()
    print("Module inputs, imports, re-exports and declaration blocks passed.")


if __name__ == "__main__":
    main()