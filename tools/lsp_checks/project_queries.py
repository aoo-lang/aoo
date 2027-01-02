"""Exercise project-wide edits and navigation through stdio."""

from pathlib import Path

import check_process
from lsp_checks.client import Client, Message, server
from test_frontend import check


def at(path: Path, source: str, word: str, start: int = 0) -> Message:
    prefix = source[:source.index(word, start)]
    return {"textDocument": {"uri": path.as_uri()}, "position": {
        "line": prefix.count("\n"), "character": len(prefix.rsplit("\n", 1)[-1].encode("utf-16-le")) // 2,
    }}


def rename(client: Client, path: Path, source: str, word: str, name: str, start: int = 0) -> Message:
    return client.request("textDocument/rename", **at(path, source, word, start), newName=name)


def refused(client: Client, method: str, explanation: str, **params: object) -> None:
    client.send(method, params, "refusal")
    while True:
        packet = check_process.receive(client.inbox, client.timeout)
        if isinstance(packet, Exception):
            raise packet
        if "method" in packet:
            client.pending.append(packet["params"])
            continue
        check(packet.get("id") == "refusal" and "result" not in packet and packet["error"]["code"] == -32803,
              repr(packet))
        check(explanation in packet["error"]["message"], repr(packet))
        return


def apply(edit: Message, sources: dict[Path, str], versions: dict[Path, int]) -> dict[Path, str]:
    updated = dict(sources)
    for document in edit["documentChanges"]:
        identifier = document["textDocument"]
        path = next(path for path in sources if path.as_uri() == identifier["uri"])
        check(identifier["version"] == versions.get(path), repr(identifier))
        source = sources[path]
        lines = source.splitlines(keepends=True)

        def offset(position: Message) -> int:
            return sum(map(len, lines[:position["line"]])) + position["character"]

        for change in sorted(document["edits"], key=lambda change: offset(change["range"]["start"]), reverse=True):
            bounds = change["range"]
            source = source[:offset(bounds["start"])] + change["newText"] + source[offset(bounds["end"]):]
        updated[path] = source
    return updated


def rename_project(compiler: Path, root: Path) -> None:
    lib, first, second = (root / name for name in ("lib.aoo", "first.aoo", "second.aoo"))
    sources = {
        lib: "module lib;\nexport i32 answer(i32 value) => value;\n/// Uses [`answer`].\nexport i32 documented() => answer(value := 5);",
        first: "import lib:{answer};\ni32 main() => answer(value := 1);",
        second: "import lib:{answer as read};\ni32 main() => read(value := 2);",
    }
    for path, source in sources.items():
        path.write_text(source, "utf-8")
    programs = [{"name": path.stem, "arguments": [path.name, lib.name, "--no-std"]} for path in (first, second)]
    with server(compiler, root, programs) as client:
        client.open(first, sources[first])
        client.open(second, sources[second])
        check(not client.diagnostics(first) and not client.diagnostics(second), "initial diagnostics")
        prepared = client.request("textDocument/prepareRename", **at(first, sources[first], "answer"))
        check(prepared["placeholder"] == "answer", repr(prepared))
        changed = apply(rename(client, first, sources[first], "answer", "result"), sources, {first: 1, second: 1})
        check(changed == {path: source.replace("answer", "result") for path, source in sources.items()}, repr(changed))
        alias = apply(rename(client, second, sources[second], "read", "load"), sources, {first: 1, second: 1})
        check(alias == sources | {second: sources[second].replace("read", "load")}, repr(alias))
        parameter = apply(rename(client, second, sources[second], "value", "input"), sources, {first: 1, second: 1})
        check(parameter == {path: source.replace("value", "input") for path, source in sources.items()}, repr(parameter))
        client.open(lib, changed[lib])
        client.edit(first, 2, changed[first])
        client.edit(second, 2, changed[second])
        check(not client.diagnostics(first, 2) and not client.diagnostics(second, 2), "rename diagnostics")
        restored = apply(rename(client, first, changed[first], "result", "answer"), changed, {lib: 1, first: 2, second: 2})
        check(restored == sources, repr(restored))


def rename_spellings(compiler: Path, root: Path) -> None:
    path = root / "spellings.aoo"
    source = ("type Point { public i32 x; }\nPoint make() { i32 x = 3; Point p = {x}; return p; }\n"
              "i32 main() { Point p = make(); auto {x} = p; auto read = [x] i32 () => x; return read(); }")
    program = [{"name": "spellings", "arguments": [path.name, "--no-std"]}]
    with server(compiler, root, program) as client:
        client.open(path, source)
        diagnostics = client.diagnostics(path)
        check(not diagnostics, repr(diagnostics))
        variants = [
            ("x;", 0, "field", source.replace("public i32 x", "public i32 field").replace("p = {x}", "p = {field = x}")
             .replace("auto {x}", "auto {x = field}")),
            ("x =", source.index("make"), "value", source.replace("i32 x =", "i32 value =").replace("p = {x}", "p = {x = value}")),
            ("x}", source.index("auto {x}"), "local", source.replace("auto {x}", "auto {local = x}")
             .replace("[x]", "[auto x = local]")),
            ("x]", source.index("[x]"), "captured", source.replace("[x]", "[auto captured = x]").replace("=> x", "=> captured")),
        ]
        for version, (word, start, name, expected) in enumerate(variants, start=1):
            before = 2 * version - 1
            changed = apply(rename(client, path, source, word, name, start), {path: source}, {path: before})
            check(changed[path] == expected, repr(changed[path]))
            client.edit(path, before + 1, changed[path])
            check(client.diagnostics(path, before + 1) == diagnostics, "changed spelling diagnostics")
            restored = apply(rename(client, path, changed[path], name, "x"), changed, {path: before + 1})
            check(restored[path] == expected.replace(name, "x"), repr(restored[path]))
            client.edit(path, before + 2, source)
            check(client.diagnostics(path, before + 2) == diagnostics, "restored spelling diagnostics")


def project_symbols_and_jumps(compiler: Path, root: Path) -> None:
    path = root / "shapes.aoo"
    source = ("module shapes;\nexport type Point { public i32 x; public i32 get(self) => self.x; }\n"
              "export trait Named { i32 cost(self); }\ntrait Named in Point { i32 cost(self) => self.x; }\n"
              "export i32 read(Point* input) => input->x;\n"
              "type Box<type T> { public T value; }\n"
              "Box<Point> make(i32 x) => {value = Point {x}};\n"
              "Point fetch(Box<Point>*? container) => make(3).value;")
    path.write_text(source, "utf-8")
    with server(compiler, root, [{"name": "shapes", "arguments": [path.name, "--no-std"]}]) as client:
        check(any(item["name"] == "Point" for item in client.request("workspace/symbol", query="pNT")), "first program")
        client.open(path, source)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        outline = client.request("textDocument/documentSymbol", textDocument={"uri": path.as_uri()})
        check("Point" in str(outline) and "children" in str(outline) and "get" in str(outline), repr(outline))
        impl = client.request("textDocument/implementation", **at(path, source, "cost"))
        check(len(impl) == 1 and impl[0]["range"]["start"]["line"] == 3, repr(impl))
        inferred = client.request("textDocument/typeDefinition", **at(path, source, "input"))
        check(len(inferred) == 1 and inferred[0]["range"]["start"]["line"] == 1, repr(inferred))
        wrapped = client.request("textDocument/typeDefinition", **at(path, source, "container"))
        check(len(wrapped) == 1 and wrapped[0]["range"]["start"]["line"] == 5, repr(wrapped))
        expression = client.request("textDocument/typeDefinition", **at(path, source, "make(3)", source.index("fetch")))
        check(len(expression) == 1 and expression[0]["range"]["start"]["line"] == 5, repr(expression))


def header_references_and_docs(compiler: Path, root: Path) -> None:
    header, first, second = (root / name for name in ("api.h", "first.aoo", "second.aoo"))
    c_source = "/** Reads the current value. */\nint c_value(void);"
    aoo = {first: 'import "C":c_value;\ni32 main() => c_value();',
           second: 'import "C":c_value as read_c;\ni32 main() => read_c();'}
    header.write_text(c_source, "utf-8")
    for path, source in aoo.items():
        path.write_text(source, "utf-8")
    programs = [{"name": path.stem, "arguments": [path.name, "--no-std", header.name]} for path in aoo]
    with server(compiler, root, programs) as client:
        client.open(first, aoo[first])
        client.open(second, aoo[second])
        overlay = "\n\n" + c_source
        client.open(header, overlay)
        hover = client.request("textDocument/hover", **at(first, aoo[first], "c_value", aoo[first].index("main")))
        check("Reads the current value." in str(hover), repr(hover))
        result = client.request("textDocument/references", **at(header, overlay, "c_value"), context={"includeDeclaration": False})
        check({(item["uri"], item["range"]["start"]["line"]) for item in result} ==
              {(path.as_uri(), line) for path in aoo for line in (0, 1)}, repr(result))
        refused(client, "textDocument/prepareRename", "C declarations", **at(first, aoo[first], "c_value"))


def rename_refusals_and_folders(compiler: Path, root: Path) -> None:
    left, right = root / "left", root / "right"
    left.mkdir()
    right.mkdir()
    main, lib = left / "main.aoo", right / "lib.aoo"
    source = ("import lib:answer;\ni32 occupied() => 3;\ni32 main() => answer() + occupied();\n"
              "type Point { public i32 x; public i32 get(self) => self.x; }\n"
              'bool enabled() => #build:flag("unused");')
    library = "module lib; export i32 answer() => 1;"
    for path, text in ((main, source), (lib, library)):
        path.write_text(text, "utf-8")
    programs = [{"name": "program", "arguments": ["left/main.aoo", "right/lib.aoo", "--no-std"]}]
    method, prepare = "textDocument/rename", "textDocument/prepareRename"
    with server(compiler, root, programs, folders=[left]) as client:
        client.open(main, source)
        check(not client.diagnostics(main), "invalid fixture")
        answer = at(main, source, "answer")
        refused(client, prepare, "outside the workspace", **answer)
        folder = {"uri": right.as_uri(), "name": right.name}
        client.send("workspace/didChangeWorkspaceFolders", {"event": {"added": [folder], "removed": []}})
        check(client.request(prepare, **answer)["placeholder"] == "answer", "second folder not added")
        refused(client, method, "adds an error", **answer, newName="occupied")
        for token in ("import", "i32", "+", "self", "#build"):
            refused(client, prepare, "rename", **at(main, source, token))
        for name in ("if", "self", "a-b", "i32", "2abc", "has space", ""):
            refused(client, method, "valid AOO identifier", **answer, newName=name)
        broken = source + "\ni32 incomplete("
        client.edit(main, 2, broken)
        refused(client, prepare, "syntax error", **answer)
        outline = client.request("textDocument/documentSymbol", textDocument={"uri": main.as_uri()})
        check(any(item["name"] == "occupied" for item in outline), repr(outline))
        client.edit(main, 3, source)
        client.send("workspace/didChangeWorkspaceFolders", {"event": {"added": [], "removed": [folder]}})
        refused(client, prepare, "outside the workspace", **answer)


def rename_uncertain(compiler: Path, root: Path) -> None:
    path = root / "main.aoo"
    source = ('i32 answer() => 1;\nif #build:flag("inactive") { i32 inactive() => answer(); }\n'
              'i32 main() => answer();')
    path.write_text(source, "utf-8")
    programs = [{"name": "program", "arguments": [path.name, "--no-std"]}]
    with server(compiler, root, programs) as client:
        client.open(path, source)
        refused(client, "textDocument/prepareRename", "main.aoo:2", **at(path, source, "answer"))
    capabilities = {"workspace": {"workspaceEdit": {"changeAnnotationSupport": {}}},
                    "textDocument": {"rename": {"honorsChangeAnnotations": True}}}
    with server(compiler, root, programs, capabilities={"workspace": capabilities["workspace"]}) as client:
        client.open(path, source)
        refused(client, "textDocument/prepareRename", "main.aoo:2", **at(path, source, "answer"))
    with server(compiler, root, programs, capabilities=capabilities) as client:
        client.open(path, source)
        edit = rename(client, path, source, "answer", "result")
        annotations = edit["changeAnnotations"]
        check(len(annotations) == 1 and next(iter(annotations.values()))["needsConfirmation"], repr(edit))
        changes = edit["documentChanges"][0]["edits"]
        check([(item["range"]["start"]["line"], "annotationId" in item) for item in changes] ==
              [(0, False), (1, True), (2, False)], repr(changes))
        generic = ("type Left { public i32 item; }\ntype Right { public i32 item; }\n"
                   "i32 read<type T>(T value) => value.item;\n"
                   "i32 sum(Left a, Right b) => read(a) + read(b);")
        client.diagnostics(path)
        client.edit(path, 2, generic)
        issues = client.diagnostics(path, 2)
        check(not issues, repr(issues))
        edit = rename(client, path, generic, "item", "entry")
        changes = edit["documentChanges"][0]["edits"]
        check([(item["range"]["start"]["line"], "annotationId" in item) for item in changes] ==
              [(0, False), (2, True)], repr(edit))


def rename_modules_and_traits(compiler: Path, root: Path) -> None:
    base, extension, app = (root / name for name in ("shape.aoo", "methods.aoo", "main.aoo"))
    sources = {
        base: ("module shape;\nexport type Point {\n public i32 x;\n"
               " /// Reads [`self:x`].\n public i32 tip(self) => self.x;\n}"),
        extension: ("module shape;\nexport type Point { public i32 count(self) => self.x; }\n"
                    "export trait Cost { i32 amount(self, i32 requested) => requested; }\n"
                    "trait Cost in Cost*;\n"
                    "export enum Token for Cost { One(Point), Another(Point) }\n"
                    "trait Cost in Point { i32 amount(self, i32 local) => local; }"),
        app: ("import module shape as shapes;\nimport shape:{Cost, Point, Token};\n"
              "i32 read(Point p) => p.amount(requested := 1);\n"
              "i32 get(Token t) => t.amount(requested := 2);\n"
              "i32 view(shapes:Point p) => p.count();"),
    }
    for path, source in sources.items():
        path.write_text(source, "utf-8")
    program = [{"name": "program", "arguments": [app.name, base.name, extension.name, "--no-std"]}]
    with server(compiler, root, program) as client:
        client.open(base, sources[base])
        client.open(app, sources[app])
        client.open(extension, sources[extension])
        issues = client.diagnostics(app)
        check(not issues, repr(issues))
        versions = {base: 1, app: 1, extension: 1}
        where = at(extension, sources[extension], "amount")
        results = client.request("textDocument/implementation", **where)
        check({(item["uri"], item["range"]["start"]["line"]) for item in results} ==
              {(extension.as_uri(), 3), (extension.as_uri(), 4), (extension.as_uri(), 5)}, repr(results))
        for old, new in (("shape;", "design"), ("Point", "Coordinate"), ("amount", "price"), ("requested", "budget")):
            owner = base if old in ("shape;", "Point") else extension
            edited = apply(rename(client, owner, sources[owner], old, new), sources, versions)
            if old == "shape;":
                expected = {path: source.replace("module shape;", "module design;").replace("import shape:", "import design:")
                            .replace("module shape as", "module design as") for path, source in sources.items()}
            else:
                expected = {path: source.replace(old, new) for path, source in sources.items()}
            check(edited == expected, (old, edited, expected))


def project_lifecycle(compiler: Path, root: Path) -> None:
    path = root / "main.aoo"
    source = "i32 value() => 1;\ni32 main() => value();\n" + "\n".join(f"i32 helper{i}() => value();" for i in range(150))
    path.write_text(source, "utf-8")
    programs = [{"name": "program", "arguments": [path.name, "--no-std"]}]
    where = at(path, source, "value")
    with server(compiler, root, programs) as client:
        client.open(path, source)
        check(not client.diagnostics(path), "invalid fixture")
        client.send("textDocument/rename", dict(where, newName="answer"), "rename")
        client.send("textDocument/documentSymbol", {"textDocument": where["textDocument"]}, "symbols")
        replies = {packet["id"]: packet["result"] for packet in (client.receive(), client.receive())}
        check(set(replies) == {"rename", "symbols"} and all(replies.values()), repr(replies))
        client.send("textDocument/rename", dict(where, newName="answer"), "stale")
        client.edit(path, 2, source.replace("=> 1", "=> 2", 1))
        while True:
            packet = check_process.receive(client.inbox, client.timeout)
            if isinstance(packet, Exception):
                raise packet
            if "method" in packet:
                client.pending.append(packet["params"])
                continue
            check(packet.get("id") == "stale" and packet.get("error", {}).get("code") == -32800, repr(packet))
            break
        edit = rename(client, path, source, "value", "answer")
        check(edit["documentChanges"][0]["textDocument"]["version"] == 2, repr(edit))