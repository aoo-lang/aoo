"""Check program inputs, module bindings and merged declarations through aoo."""

import argparse
import os
import shutil
from pathlib import Path
from tempfile import TemporaryDirectory

from stage_schema import records
from test_frontend import check, diagnostics, run


class Options(argparse.Namespace):
    executable: Path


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


def check_split_standard_library(executable: Path, root: Path) -> None:
    development = Path(__file__).resolve().parents[1] / "std"
    installed = install_compiler(executable, root)
    library = root / "lib/aoo/std"
    shutil.copytree(development, library)
    code = ('import std:{container:{String, Array}, fmt:Display, io:println}; '
            'i32 main() { Array<u8> values = Array<u8>:new(); '
            'usize count = values.len(); Display* item = &count as Display*; '
            'String text = String:fromFormat(f"len={item}"); println(text); return 0; }')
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
            check({standard_library / path for path in ("container/array.aoo", "container/string.aoo",
                                                         "fmt/primitives.aoo", "io/print.aoo")} <= files,
                  "standard library did not load the expected split sources")

    replacement = write(root, "replacements.aoo", "module std:container; export type Array<type T> { public T item; } "
                        "export type String { public u8 item; }")
    use_replacement = ('import std:container:{Array, String}; i32 main() { Array<u8> a = {item = 21}; '
                       'String b = {item = 21}; return (a.item + b.item) as i32; }')
    result = run(installed, "--no-std-module", "std:container", replacement, "--emit", "mir", "--literal-code",
                 use_replacement, shipped_std=True)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode(errors="replace"))
    bodies = records("mir", result.stdout)
    check(bodies and all(row["complete"] and Path(str(row["file"])).parent != library / "container" for row in bodies),
          "excluding std:container kept part of the original module")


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
                        "import pkg:{leaf as item, leaf:{nested, deep:value}}; import pkg:**; import diamond:*; "
                        'import right:strlen; import "C":{malloc, free as release}; import pkg:leaf as scoped;'])
    cases = (
        ("import pkg:secret;", "resolve.missing-export"),
        ("import pkg:leaf:deep;", "resolve.missing-export"),
        ("import module pkg:data;", "resolve.unknown-module"),
        ("import pkg:unknown:value;", "resolve.unknown-module"),
        ("import pkg:leaf; import module pkg:leaf;", "resolve.import-conflict"),
        ("import pkg:data as x; import pkg:leaf as x;", "resolve.import-conflict"),
        ("import module pkg:**; u8 deep = 1;", "resolve.import-conflict"),
        ("import pkg:**; u8 value = 1;", "resolve.import-conflict"),
        ("import module pkg:*; u8 leaf = 0;", "resolve.import-conflict"),
        ("import pkg:*; u8 data = 0;", "resolve.import-conflict"),
        ('import "C":sys:strlen;', "resolve.c-path"),
        ("module api; import pkg:data;", "resolve.import-conflict"),
    )
    for source, code in cases:
        expect(executable, [*common, source], ("<literal-code>", 1, code))
    expect(executable, [*common, "import pkg:*; u8 value = 1; import module pkg:leaf as mod;"])
    expect(executable, [*common, "import module pkg:**; u8 pkg = 0;"])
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


def check_aliases(executable: Path, root: Path) -> None:
    lib = write(root, "alias_library.aoo",
                "module alias_library; usize padding = 1; export type Bytes<usize N> = u8[N + padding]; "
                "type Box<type T> { public T value; } export type Both = Box;")
    api = write(root, "alias_api.aoo", "module alias_api; export alias_library:{Bytes, Both};")
    user = write(root, "alias_user.aoo",
                 "import alias_api:Bytes as Data; import module alias_api as lib; usize padding = 2; "
                 "i32 main() { Data<padding> bytes = [1, 2, 3]; lib:Both<u8> box {value = bytes[2]}; "
                 "return box.value as i32; }")
    for order in ((lib, api, user), (user, api, lib)):
        result = run(executable, "--emit", "ir", *order)
        check(result.returncode == 0 and not result.stderr and b"define" in result.stdout, result.stderr.decode())


def check_blocks(executable: Path, root: Path) -> None:
    first = write(root, "first.aoo", "module app; export type T { u8 x; } enum E as u8 { X } "
                  "type Tag = u8; trait One {} trait Two {} enum F for One { X } u8 taken = 1;")
    second = write(root, "second.aoo", "module app; export type T {} enum E as Tag {} enum F for One {}")
    for order in ((first, second), (second, first)):
        expect(executable, list(order))
    source = ("module app;\ntype T [u8 y;]\nenum E as u16 { Y }\nenum F for Two {}\n"
              "enum Empty {}\nu8 taken = 0;\nvoid f() {} void f(u8 x) {}")
    expect(executable, [first, "--literal-code", source],
           (first.name, 1, "resolve.block-export"), (first.name, 1, "resolve.block-layout"),
           (first.name, 1, "resolve.block-fields"), (first.name, 1, "resolve.enum-header"),
           (first.name, 1, "resolve.block-variants"), (first.name, 1, "resolve.enum-header"),
           ("<literal-code>", 5, "resolve.empty-enum"), (first.name, 1, "resolve.duplicate-name"),
           ("<literal-code>", 7, "resolve.duplicate-name"))
    expect(executable, [first, "--literal-code", "module app; enum E {}"], (first.name, 1, "resolve.enum-header"))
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
    peer = write(root, "peer.aoo", "module app; import origin:Show as Visible; enum E as u8 for Visible { X }")
    expect(executable, [traits, peer, "--literal-code",
                        "module app; import module origin as lib; enum E as lib:Tag for lib:Show {}"])
    expect(executable, ["--literal-code", "void active() if false {} void active() {}"],
           ("<literal-code>", 1, "resolve.duplicate-name"))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    executable = parser.parse_args(namespace=Options()).executable.resolve()
    with TemporaryDirectory(dir=executable.parent) as temporary:
        root = Path(temporary)
        check_inputs(executable, root)
        check_standard_inputs(executable, root / "installed")
        check_split_standard_library(executable, root / "split")
        check_imports(executable, root)
        check_reexports(executable, root)
        check_blocks(executable, root)
        check_aliases(executable, root)
    print("Module inputs, imports, re-exports and declaration blocks passed.")


if __name__ == "__main__":
    main()