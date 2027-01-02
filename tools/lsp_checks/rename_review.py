"""Regressions from the review of project-wide renaming."""

from pathlib import Path
import re

from lsp_checks.client import server
from lsp_checks.project_queries import apply, at, refused, rename
from test_frontend import check


ROOT = Path(__file__).resolve().parents[2]
ANNOTATIONS = {"workspace": {"workspaceEdit": {"changeAnnotationSupport": {}}},
               "textDocument": {"rename": {"honorsChangeAnnotations": True}}}


def rename_reexported_names(compiler: Path, root: Path) -> None:
    original, facade, relay, main = (root / name for name in ("geo.aoo", "facade.aoo", "relay.aoo", "main.aoo"))
    sources = {
        original: "module geo; export type Point { public i32 x; } export trait Flat {}",
        facade: ("module facade; export geo:{Point as Shape, Flat as Surface}; "
                 "public i32 inner() => 0; export module:inner as outer;"),
        relay: "module relay; export facade:{Shape, Surface, outer}; export facade:Shape as Figure;",
        main: ("import relay:{Shape, Surface, outer, Figure}; import module facade;\n"
               "/// See [`Shape`] and [`facade:Shape`].\n"
               "i32 x(Shape* p) => p->x; i32 y(facade:Shape* p) => p->x;\n"
               "type SurfacePointer = Surface*; type Other = Figure; i32 main() => outer();"),
    }
    for path, source in sources.items():
        path.write_text(source, encoding="utf-8")
    inputs = [{"name": "reexports", "arguments": [*map(str, sources), "--no-std"]}]
    with server(compiler, root, inputs) as client:
        client.open(main, sources[main])
        client.open(facade, sources[facade])
        check(not client.diagnostics(main) and not client.diagnostics(facade), "invalid re-export fixture")
        for old, new, path, start in (
            ("Shape", "Form", facade, 0), ("Shape", "Form", main, 0),
            ("Shape", "Form", main, sources[main].index("facade:Shape*")),
            ("Surface", "Plane", main, 0), ("outer", "published", main, 0),
            ("Point", "Vertex", facade, 0),
        ):
            edit = rename(client, path, sources[path], old, new, start)
            changed = apply(edit, sources, {main: 1, facade: 1})
            expected = {item: re.sub(rf"\b{old}\b", new, text) for item, text in sources.items()}
            check(changed == expected, repr(changed))


def rename_labels(compiler: Path, root: Path) -> None:
    path = root / "labels.aoo"
    source = """i32 sum<i32... xs>() => ...+'a(xs'a);
i32 main() {
    'outer: for (i32! i = 0; i < 4; i += 1) {
        if (i < 2) continue 'outer;
        break 'outer;
    }
    return sum<1, 2>();
}"""
    path.write_text(source, encoding="utf-8")
    with server(compiler, root, [{"name": "labels", "arguments": [path.name, "--no-std"]}]) as client:
        client.open(path, source)
        check(not client.diagnostics(path), "invalid label fixture")
        for old, selector, start in (("outer", "outer", 0), ("outer", "outer", source.index("continue")),
                                     ("a", "a(xs", 0), ("a", "a);", 0)):
            prepared = client.request("textDocument/prepareRename", **at(path, source, selector, start))
            check(prepared["placeholder"] == old, repr(prepared))
            edit = rename(client, path, source, selector, "renamed", start)
            changed = apply(edit, {path: source}, {path: 1})[path]
            check(changed == source.replace("'" + old, "'renamed"), changed)


def ordinary_header_comments(compiler: Path, root: Path) -> None:
    header, path = root / "library.h", root / "app.aoo"
    header.write_text("""// License text

int ignored(void);
int trailing(void); // Same-line description.
// ------------------
// Adjacent description.
int leading(void);

// ==================
int separator(void);

/** Formal documentation. */
int formal(void);
""", encoding="utf-8")
    source = ('import "C":{ignored, trailing, leading, separator, formal};\n'
              'i32 result() => ignored() + trailing() + leading() + separator() + formal();')
    path.write_text(source, encoding="utf-8")
    with server(compiler, root, [{"name": "comments", "arguments": [path.name, header.name, "--no-std"]}]) as client:
        client.open(path, source)
        check(not client.diagnostics(path), "unexpected C import diagnostics")
        for name, expected in (("ignored", ""), ("trailing", "Same-line description."),
                               ("leading", "Adjacent description."), ("separator", ""), ("formal", "Formal documentation.")):
            reply = client.request("textDocument/hover", **at(path, source, name, source.index("i32 result")))
            lines = reply["contents"]["value"].strip().split("\n\n")
            check(lines[2:] == ([expected] if expected else []), repr(reply))


def rename_std_and_builtins(compiler: Path, root: Path) -> None:
    path = root / "main.aoo"
    fields = ("value", "key", "name", "index", "ptr", "tag")
    source = ('import std:io:println;\ntype Node { ' + " ".join(f"public i32 {name};" for name in fields)
              + ' public usize len(self) => 1; }\n'
              'usize size(u8[] bytes, Node* node) => bytes.len() + node->len();\n'
              'i32 main() { Node node = {' + ", ".join(f"{name} = 1" for name in fields)
              + '}; println("{}", ' + " + ".join(f"node.{name}" for name in fields) + '); return 0; }')
    path.write_text(source, "utf-8")
    program = [{"name": "app", "arguments": [path.name]}]
    with server(compiler, root, program) as client:
        client.open(path, source)
        check(not client.diagnostics(path), "invalid standard-library fixture")
        for name in (*fields, "len"):
            change = rename(client, path, source, name, "renamed")
            changed = apply(change, {path: source}, {path: 1})[path]
            if name == "len":
                expected = source.replace("usize len(self)", "usize renamed(self)").replace("node->len()", "node->renamed()")
            else:
                expected = source.replace(f"i32 {name};", "i32 renamed;").replace(f"{name} = 1", "renamed = 1")
                expected = expected.replace(f"node.{name}", "node.renamed")
            check(changed == expected and "changeAnnotations" not in change, (name, change))
        sink = ('import std:io:ByteSink;\ntype Sink { trait ByteSink { void append(self!, u8[] bytes) {} } }\n'
                'i32 main() { Sink! out = {}; out.appendFormat(f"number {2u8}"); return 0; }')
        client.edit(path, 2, sink)
        issues = client.diagnostics(path, 2)
        check(not issues, repr(issues))
        refused(client, "textDocument/rename", "outside the workspace", **at(path, sink, "append"), newName="write")

    builtins = ('type Buffer { public usize len(self) => 1; public u32 toBits(self) => 2; }\n'
                'usize total(u8[] bytes, Buffer* buffer) => bytes.len() + buffer->len();\n'
                'u32 bits(f32 number, Buffer buffer) => number.toBits() + buffer.toBits() + f32:fromBits(0).toBits();')
    path.write_text(builtins, "utf-8")
    with server(compiler, root, [{"name": "builtins", "arguments": [path.name, "--no-std"]}]) as client:
        client.open(path, builtins)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        for name, expected in (
            ("len", builtins.replace("usize len(self)", "usize renamed(self)").replace("buffer->len()", "buffer->renamed()")),
            ("toBits", builtins.replace("u32 toBits(self)", "u32 renamed(self)").replace("buffer.toBits()", "buffer.renamed()")),
        ):
            edit = rename(client, path, builtins, name, "renamed")
            check("changeAnnotations" not in edit and apply(edit, {path: builtins}, {path: 1})[path] == expected, repr(edit))

    outside = root / "outside"
    inside = root / "inside"
    inside.mkdir()
    outside.mkdir()
    app, lib = inside / "app.aoo", outside / "lib.aoo"
    app_code = ("import lib:read;\nexport type Left { public i32 item; }\n"
                "type Right { public i32 item; }\ni32 sum(Left a, Right b) => read(a) + read(b);")
    app.write_text(app_code, "utf-8")
    lib.write_text("module lib; export i32 read<type T>(T value) => value.item;", "utf-8")
    inputs = [{"name": "generic", "arguments": [str(app), str(lib), "--no-std"]}]
    with server(compiler, root, inputs, folders=[inside], capabilities=ANNOTATIONS) as client:
        client.open(app, app_code)
        check(not client.diagnostics(app), "invalid outside-workspace fixture")
        refused(client, "textDocument/rename", "The rename adds an error at", **at(app, app_code, "item"), newName="entry")


def rename_current_module(compiler: Path, root: Path) -> None:
    first, second, app = (root / name for name in ("one.aoo", "two.aoo", "main.aoo"))
    for namespace in ("shapes", "outer:shapes"):
        sources = {
            first: f"module {namespace};\npublic i32 one() => 1;",
            second: f"module {namespace};\nexport i32 two() => module:one() + 1;",
            app: f"import {namespace}:two;\ni32 main() => two();",
        }
        for path, source in sources.items():
            path.write_text(source, "utf-8")
        inputs = [{"name": "shapes", "arguments": [*map(str, sources), "--no-std"]}]
        with server(compiler, root, inputs) as client:
            client.open(second, sources[second])
            check(not client.diagnostics(second), "invalid module fixture")
            refused(client, "textDocument/prepareRename", "two.aoo:2", **at(second, sources[second], "module:one"))
            for old, new in (("shapes", "forms"), *((("outer", "inner"),) if ":" in namespace else ())):
                edit = rename(client, second, sources[second], old, new)
                check(apply(edit, sources, {second: 1}) == {path: text.replace(old, new) for path, text in sources.items()}, repr(edit))

    code = "import std:container:Entry;\ni32 main() => 0;"
    app.write_text(code, "utf-8")
    inputs = [{"name": "std", "arguments": [app.name]}]
    with server(compiler, root, inputs, folders=[root, ROOT / "std"], capabilities=ANNOTATIONS) as client:
        client.open(app, code)
        client.diagnostics(app)
        edit = rename(client, app, code, "container", "containers")
        documents = edit["documentChanges"]
        check(any(item["textDocument"]["uri"] == (ROOT / "std/container/entry.aoo").as_uri() for item in documents), repr(edit))
        for item in documents:
            uri = item["textDocument"]["uri"]
            path = next(path for path in [app, *(ROOT / "std").rglob("*.aoo")] if path.as_uri() == uri)
            lines = (code if path == app else path.read_text(encoding="utf-8")).splitlines()
            for change in item["edits"]:
                a, b = change["range"]["start"], change["range"]["end"]
                check(a["line"] == b["line"] and lines[a["line"]][a["character"]:b["character"]] == "container", repr(change))


def rename_handles(compiler: Path, root: Path) -> None:
    path = root / "main.aoo"
    source = ('type H { public u8 value; public u8 other; }\n'
              'u8 read(H* p) => p->(H:value) + (*p).(H:value) + p->(H:type:fields[0]);\n'
              'bool named() => H:type:fields[0]:name == "value";\n'
              'type Mixed<type T, type U> { public T first; public U second; }\n'
              'u32 mixed(Mixed<u16, u32> value) => value.(Mixed<u16, u32>:type:fields[1]);\n'
              'enum Choice { One, Two }\n'
              'u64 tag() => Choice:One:tag as u64;\n'
              'u64 ordinal() => Choice:enum:variants[0]:tag as u64;\n'
              'u8 sum(H p) { u8! total = 0; for auto field in H:type:fields { total += p.(field); } return total; }')
    path.write_text(source, "utf-8")
    with server(compiler, root, [{"name": "handles", "arguments": [path.name, "--no-std"]}]) as client:
        client.open(path, source)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        for name, replacement, expected in (
            ("value;", "reading", source.replace("public u8 value;", "public u8 reading;").replace("H:value", "H:reading")),
            ("H {", "Reading", source.replace("H", "Reading")),
            ("second;", "last", source.replace("U second;", "U last;")),
            ("One,", "First", source.replace("One", "First")),
        ):
            edit = rename(client, path, source, name, replacement)
            check("changeAnnotations" not in edit, repr(edit))
            check(apply(edit, {path: source}, {path: 1})[path] == expected, (name, edit))


def rename_discarded_names(compiler: Path, root: Path) -> None:
    path, lib = root / "main.aoo", root / "lib.aoo"
    lib_code = "module lib; export i32 answer() => 1;"
    source = ('if #build:flag("trace") {\n i32 traced(i32 total) => total;\n'
              ' i32 use() => called<Size := 1>(total := 1) + lib:answer();\n}\n'
              'i32 called<usize Size := 2>(i32 total) => total + (Size as i32);\n'
              'i32 main() { i32 total = 1; return called(total := total); }')
    for file, code in ((path, source), (lib, lib_code)):
        file.write_text(code, "utf-8")
    inputs = [{"name": "discarded", "arguments": [path.name, lib.name, "--no-std"]}]
    with server(compiler, root, inputs, capabilities=ANNOTATIONS) as client:
        client.open(path, source)
        client.open(lib, lib_code)
        check(not client.diagnostics(path), "invalid discarded fixture")
        edit = rename(client, path, source, "total = 1", "local")
        check("changeAnnotations" not in edit, repr(edit))
        expect = source.replace("i32 total = 1", "i32 local = 1").replace("total := total", "total := local")
        check(apply(edit, {path: source}, {path: 1})[path] == expect, repr(edit))
        for owner, code, word, replacement, start in (
            (path, source, "total)", "amount", source.index("i32 called")),
            (path, source, "Size :=", "Width", source.index("i32 called")),
            (lib, lib_code, "answer", "result", 0),
        ):
            edit = rename(client, owner, code, word, replacement, start)
            annotated = [change for doc in edit["documentChanges"] for change in doc["edits"] if "annotationId" in change]
            check(len(annotated) == 1 and annotated[0]["range"]["start"]["line"] == 2, repr(edit))


def rename_ignored_code(compiler: Path, root: Path) -> None:
    path, library = root / "main.aoo", root / "lib.aoo"
    library_source = "module lib; export i32 imported() => 1;"
    library.write_text(library_source, "utf-8")
    source = '''import lib:imported;
i32 helper() => 42;
i32 f<type T>(i32 p) {
    i32 local = 2;
    if false { return p; }
    #v:note(imported, helper, p, local, T, "imported helper p local T" /* imported helper p local T */)
    return p + local;
}
i32 main() => f<u8>(1);
'''
    path.write_text(source, "utf-8")
    program = [{"name": "ignored", "arguments": [path.name, library.name, "--no-std"]}]
    with server(compiler, root, program, capabilities=ANNOTATIONS) as client:
        client.open(path, source)
        client.open(library, library_source)
        client.diagnostics(path)
        for old in ("imported", "helper", "p", "local", "T"):
            owner, text = (library, library_source) if old == "imported" else (path, source)
            edit = rename(client, owner, text, "p)" if old == "p" else old, "replacement")
            annotations = edit["changeAnnotations"]
            annotated = [change for doc in edit["documentChanges"] for change in doc["edits"] if "annotationId" in change]
            check(sorted(change["range"]["start"]["line"] for change in annotated) == ([4, 5] if old == "p" else [5]), repr(edit))
            check(all(annotations[change["annotationId"]]["needsConfirmation"] for change in annotated), repr(edit))
            quoted = '"imported helper p local T" /* imported helper p local T */'
            expected = re.sub(rf"\b{old}\b", "replacement", source.replace(quoted, "__quoted__")).replace("__quoted__", quoted)
            changes = apply(edit, {path: source, library: library_source}, {path: 1, library: 1})
            check(changes == {path: expected, library: library_source.replace("imported", "replacement") if old == "imported" else library_source}, repr(edit))
    with server(compiler, root, program) as client:
        client.open(path, source)
        client.diagnostics(path)
        refused(client, "textDocument/rename", "The client cannot confirm these uncertain references", **at(path, source, "p)"), newName="other")


def rename_parameters_and_requirements(compiler: Path, root: Path) -> None:
    path = root / "main.aoo"
    source = ('type Box<type T, usize N, type... Ts> { public T[N] value; }\n'
              'type Box<type T, usize N, type... Ts> { public T* place(self) => &self.value[0]; }\n'
              'enum Code<type T> { Item(T) }\nenum Code<type T> { bool ready(self) => true; }\n'
              'type Example = Box<T := i32, N := 1, Ts := u8; u16>;\n'
              'trait Counted { i32 count; i32 twice(self) => self.count * 2; }\n'
              'trait Other { i32 count; }\ntrait Alias = Counted;\n'
              'type Bag { public i32 count; trait Counted {} trait Other {} }\n'
              'type Jar { public i32 count; }\n'
              'type Jug<type T> { public i32 count; }\n'
              'trait Alias in Jug<type T> {}\n'
              'type Bowl { public i32 count; }\ntrait Other in Bowl {}\n'
              'i32 totals(Bag bag, Jug<u8> jug, Jar jar, Bowl bowl) => '
              '(Counted in bag).count + jug.count + jar.count + bowl.count + bag.twice();')
    path.write_text(source, "utf-8")
    inputs = [{"name": "members", "arguments": [path.name, "--no-std"]}]
    with server(compiler, root, inputs) as client:
        client.open(path, source)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        implementations = client.request("textDocument/implementation", **at(path, source, "Alias ="))
        check({item["range"]["start"]["line"] for item in implementations} == {8, 11}, repr(implementations))
        for old, new, start, expected_count in (("T", "Element", 0, 5), ("N", "Length", source.index("type Box", 5), 4),
                                                 ("Ts", "Rest", 0, 3), ("T", "Payload", source.index("enum Code"), 3)):
            edit = rename(client, path, source, old, new, start)
            check(len(edit["documentChanges"][0]["edits"]) == expected_count, (old, edit))
            changed = apply(edit, {path: source}, {path: 1})[path]
            check("Jug<type T>" in changed, changed)
        expected = source.replace("count", "size").replace("Jar { public i32 size", "Jar { public i32 count").replace("jar.size", "jar.count")
        for version, start in ((1, source.index("trait Counted")), (3, source.index("type Bag"))):
            edit = rename(client, path, source, "count", "size", start)
            changed = apply(edit, {path: source}, {path: version})
            check(changed[path] == expected, repr(changed[path]))
            client.edit(path, version + 1, expected)
            check(client.diagnostics(path, version + 1) == issues, "renamed field diagnostics")
            edit = rename(client, path, expected, "size", "count", start)
            check(apply(edit, changed, {path: version + 1})[path] == source, repr(edit))
            client.edit(path, version + 2, source)
            check(client.diagnostics(path, version + 2) == issues, "restored field diagnostics")


def rename_generic_destructure_and_outline(compiler: Path, root: Path) -> None:
    path = root / "main.aoo"
    source = ('type Left { public i32 x; }\ntype Right { public i32 x; }\n'
              'i32 read<type T>(~T value) { auto {x} = value; return x; }\n'
              'i32 sum(~Left a, ~Right b) => read(~a) + read(~b);\n'
              'type Entry<type K, type V> { public V value; }\n'
              'u8 first<type... Ts>(Entry<Ts, u8>... xs) => xs[0].value;\n'
              'type End { ~self {} i32 op+(self, i32 rhs) => rhs; }')
    path.write_text(source, "utf-8")
    with server(compiler, root, [{"name": "review", "arguments": [path.name, "--no-std"]}], capabilities=ANNOTATIONS) as client:
        client.open(path, source)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        local = rename(client, path, source, "x}", "local", source.index("auto {x}"))
        check("changeAnnotations" not in local, repr(local))
        check(apply(local, {path: source}, {path: 1})[path] ==
              source.replace("auto {x}", "auto {local = x}").replace("return x;", "return local;"), repr(local))
        field = rename(client, path, source, "x;", "item")
        check(apply(field, {path: source}, {path: 1})[path] ==
              source.replace("Left { public i32 x", "Left { public i32 item").replace("auto {x}", "auto {x = item}"), repr(field))
        annotated = [change for doc in field["documentChanges"] for change in doc["edits"] if "annotationId" in change]
        check(len(annotated) == 1 and annotated[0]["newText"] == "x = item", repr(field))
        pack = rename(client, path, source, "value;", "item", source.index("type Entry"))
        check("changeAnnotations" not in pack and apply(pack, {path: source}, {path: 1})[path] ==
              source.replace("public V value", "public V item").replace("xs[0].value", "xs[0].item"), repr(pack))
        outline = client.request("textDocument/documentSymbol", textDocument={"uri": path.as_uri()})
        children = next(item["children"] for item in outline if item["name"] == "End")
        check(any(item["name"] == "~self" for item in children) and any(item["kind"] == 25 for item in children), repr(children))