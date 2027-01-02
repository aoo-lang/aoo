from __future__ import annotations

import shutil
from pathlib import Path

from test_frontend import ROOT, check
from lsp_checks.client import Message, server

from .support import span, MARKDOWN, exact


def documentation(compiler: Path, root: Path) -> None:
    path = ROOT / "tests/lexical/documentation_comments.aoo"
    code = path.read_text("utf-8")
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        lines = code.splitlines(keepends=True)
        expected: list[tuple[str, Message]] = []
        for line in (6, 38, 40, 59, 50):
            word = "Missing:name" if line == 50 else "/// This comment documents nothing."
            offset = sum(map(len, lines[:line - 1])) + lines[line - 1].index(word)
            expected.append(("doc.unknown-path" if line == 50 else "doc.unattached", span(code, offset, word)))
        check(len(issues) == len(expected) and all(
            item["severity"] == 2 and (item["code"], item["range"]) in expected for item in issues
        ) and all(any(item["range"] == at for item in issues) for _, at in expected), repr(issues))
        exact(client, path, code, "module geometry_docs", "geometry_docs", "module geometry_docs",
              "Shapes and their measurements.\n\nThis paragraph also documents the module.")
        exact(client, path, code, "sides = defaultSides", "defaultSides", "export (global) u64 defaultSides",
              f"The number of sides that [`Polygon`]({path.as_uri()}#L19) starts with.")
        output = ROOT / "std/io/print.aoo"
        print_line = next(i for i, line in enumerate(output.read_text("utf-8").splitlines(), 1) if line.startswith("export void print<"))
        polygon = (f"A shape with straight sides. See [`Polygon:area`]({path.as_uri()}#L30) and "
                   f"[`std:io:print`]({output.as_uri()}#L{print_line}).\n\n# Examples\n\n"
                   "```aoo\nauto square = Polygon {sides = 4};\n```\n\n"
                   "This text is another paragraph of the documentation of `Polygon`.")
        for snippet in ("Polygon { // OK: The text", "Polygon { // OK: The documentation"):
            exact(client, path, code, snippet, "Polygon", "export type Polygon", polygon, layout=(40, 8))
        for name in ("x", "y"):
            exact(client, path, code, name + " = 0", name, f"(field) f64 Polygon:{name} = 0", "The position of the center.")
        exact(client, path, code, "area(self)", "area", "f64 Polygon:area(self)",
              "This line is part of the text.\nThis line is part of the same text.")
        exact(client, path, code, "clear(self!)", "clear", "void Polygon:clear(self!)")
        exact(client, path, code, "show(self)", "show", "void Polygon:show(self)")
        exact(client, path, code, "tag = 0", "tag", "(field) u64 Polygon:tag = 0")
        exact(client, path, code, "~self", "self", "(local) ~Polygon self", "Destroys the shape.")
        exact(client, path, code, "enum Axis", "Axis", "enum Axis", "See `Missing:name`.", layout=(1, 1))
        exact(client, path, code, "Horizontal,", "Horizontal", "(variant) Axis:Horizontal", "The horizontal axis.")
        client.close(path)
        path = root / "comments.aoo"
        code = ("/// [`Missing`] [`absent:path`]\r\n/// `[``not_a_link``]`\r\n/// ~~~cpp\r\n"
                "/// [`NoWarning`]\r\n/// ~~~\r\n/// \r\n///  Keep one space.\r\n"
                "u64 a = 1, b = 2;\r\n/** /// */\r\n//// ignored\r\nvoid empty() {}\r\n/// orphan")
        client.open(path, code)
        issues = client.diagnostics(path)
        check(sorted(item["code"] for item in issues) == ["doc.unattached", "doc.unknown-path", "doc.unknown-path"], repr(issues))
        exact(client, path, code, "b = 2", "b", "(global) u64 b",
              "`Missing` `absent:path`\n`[``not_a_link``]`\n~~~cpp\n[`NoWarning`]\n~~~\n\n Keep one space.")
        exact(client, path, code, "empty()", "empty", "void empty()")
        code = ("/// A value.\n///\n///     auto v = 1i32;\n///     // [`ExampleOnly`]\n"
                "type Value { public i32 x; }\n"
                "type Alias = Value;\n"
                "/// See [`Alias:x`], [`v:x`] and [`v`].\n"
                "void read(Value v) {}\n"
                "trait Reader { void get(self); }\n"
                "/// Implementation.\ntrait Reader in Value { void get(self) {} }\n"
                "/// Missing.\nimport std:io:print;")
        client.edit(path, 2, code)
        issues = client.diagnostics(path, 2)
        check([item["code"] for item in issues] == ["doc.unattached"], repr(issues))
        exact(client, path, code, "type Value", "Value", "type Value",
              "A value.\n\n```aoo\nauto v = 1i32;\n// [`ExampleOnly`]\n```", layout=(4, 4))
        exact(client, path, code, "read(Value", "read", "void read(Value v)",
              f"See [`Alias:x`]({path.as_uri()}#L5), [`v:x`]({path.as_uri()}#L5) and [`v`]({path.as_uri()}#L8).")
        exact(client, path, code, "trait Reader in", "trait", "trait Reader in Value", "Implementation.")
    with server(compiler, root, capabilities={"textDocument": {"hover": {"contentFormat": ["plaintext"]}}}) as client:
        code = "/// See [`main`].\ni32 main() => 0;"
        client.open(path, code)
        exact(client, path, code, "main()", "main", "i32 main()", "See main.", plaintext=True)


def standard_documentation(compiler: Path, root: Path) -> None:
    installed = root / "bin" / compiler.name
    installed.parent.mkdir()
    try:
        installed.hardlink_to(compiler)
    except OSError:
        shutil.copyfile(compiler, installed)
    library = root / "lib/aoo/std/sample.aoo"
    library.parent.mkdir(parents=True)
    source = ("module std:sample;\n/// Returns a number. See [`absent`].\n"
              "export i32 number() => 42;\n/// Unattached.")
    library.write_bytes(source.encode())
    app = root / "uses_std.aoo"
    code = "import std:sample:number;\ni32 main() => number();"
    with server(installed, root, capabilities=MARKDOWN) as client:
        client.open(app, code)
        check(not client.diagnostics(app), "standard library warnings leaked into the application")
        for snippet in ("sample:number", "number()"):
            exact(client, app, code, snippet, "number", "import i32 std:sample:number()", "Returns a number. See `absent`.")
        issues = client.diagnostics(library, None)
        check(len(issues) == 2, repr(issues))
        for name, word in (("unknown-path", "absent"), ("unattached", "/// Unattached.")):
            check(any(d["severity"] == 2 and d["code"] == "doc." + name
                      and d["range"] == span(source, source.index(word), word) for d in issues), repr(issues))
        client.open(library, source)
        direct = client.diagnostics(library)
        check(direct == issues, repr(direct))
        exact(client, library, source, "number()", "number", "export i32 number()", "Returns a number. See `absent`.")


def documentation_lists(compiler: Path, root: Path) -> None:
    path = root / "lists.aoo"
    body = ("- First.\n\n    Continued, see [`g`].\n\n    - Nested.\n\n"
            "        See [`missing`] or [`g`].\n\n"
            "        ```\n        [`example`]\n        ```\n\n"
            "10. Ordered.\n\n    See [`g`].\n\n    1) Nested.\n\n        See [`g`].\n\n"
            "11. More.\n\n        auto v = 1; // [`literal`]\n\n"
            "Outside.\n\n    auto x = 1; // [`literal`]")
    code = "void g() {}\n" + "".join("/// " + line + "\n" for line in body.splitlines()) + "void f() {}"
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(len(issues) == 1 and issues[0]["code"] == "doc.unknown-path" and
              issues[0]["range"] == span(code, code.index("missing"), "missing"), repr(issues))
        expected = (body.replace("[`g`]", f"[`g`]({path.as_uri()}#L1)").replace("[`missing`]", "`missing`")
                    .replace("```\n        [", "```aoo\n        [")
                    .replace("        auto v = 1; // [`literal`]", "    ```aoo\n    auto v = 1; // [`literal`]\n    ```")
                    .replace("    auto x = 1; // [`literal`]", "```aoo\nauto x = 1; // [`literal`]\n```"))
        exact(client, path, code, "f()", "f", "void f()", expected)


def documentation_program(compiler: Path, root: Path) -> None:
    a, b, api, app = (root / name for name in ("z #库.aoo", "a.aoo", "docs_api.aoo", "docs_app.aoo"))
    peer = root / "api_peer.aoo"
    relay = root / "relay.aoo"
    files = {
        peer: "module api; import geo:Point; Point copy() => module:create();",
        relay: "module relay; export api:*; import geo:Point; Point copy() => module:create();",
        a: ("/// First module.\nmodule geo;\n/// First block. See [`Point:x`].\n"
            "export type Point { public i32 x; }\n/// Returns [`Point`].\nexport Point create() => {x = 1};"),
        b: "/// Second module.\nmodule geo;\n/// Second block.\nexport type Point {}",
        api: "module api;\nexport geo:create;",
        app: ("import api:create as build;\nimport module geo as g;\nimport geo:Point;\n"
              "/// [`g:Point:x`] [`build`] [`api:create`]\n"
              "void use() { Point p = build(); auto c = build(); missing; }"),
    }
    for path, source in files.items():
        path.write_bytes(source.encode())
    program: Message = {"name": "docs", "arguments": ["--no-std", *(path.name for path in files)]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        for path, code in files.items():
            client.open(path, code)
        issues = client.diagnostics(app)
        check(issues and all(item["severity"] == 1 for item in issues), repr(issues))
        for path, snippet, word, signature in (
            (api, "geo:create", "create", "export Point create()"),
            (app, "api:create", "create", "import Point geo:create()"),
            (app, "as build", "build", "(alias = geo:create) Point build()"),
            (app, "build()", "build", "(alias = geo:create) Point build()"),
        ):
            exact(client, path, files[path], snippet, word, signature,
                  f"Returns [`Point`]({a.as_uri()}#L4).")
        for path in (peer, relay):
            exact(client, path, files[path], "create()", "create", "export Point create()",
                  f"Returns [`Point`]({a.as_uri()}#L4).")
        for path in (a, b):
            exact(client, path, files[path], "module geo", "geo", "module geo", "First module.\n\nSecond module.")
        exact(client, app, files[app], "as g", "g", "(alias = geo) module g", "First module.\n\nSecond module.")
        exact(client, app, files[app], "Point p", "Point", "import type geo:Point",
              f"First block. See [`Point:x`]({a.as_uri()}#L4).\n\nSecond block.", layout=(4, 4))
        exact(client, app, files[app], "use()", "use", "void use()",
              f"[`g:Point:x`]({a.as_uri()}#L4) [`build`]({a.as_uri()}#L6) [`api:create`]({a.as_uri()}#L6)")
        exact(client, app, files[app], "Point p", "p", "(local) Point p")
        exact(client, app, files[app], "c = build", "c", ("(local) auto c", "auto = Point"))
        client.edit(a, 2, files[a].replace("Returns", "Creates"))
        exact(client, app, files[app], "build()", "build", "(alias = geo:create) Point build()", f"Creates [`Point`]({a.as_uri()}#L4).")


def declarations(compiler: Path, root: Path) -> None:
    path = root / "signatures.aoo"
    code = """module geo;
type Size = u64;
export u64 limit = 42;
type Vec2 {
    public i32 x;
    public void reset(self!) { self.x = 0; }
    public Vec2 make() => {x = 1};
}
type Box<type T> { public T get(self) => self.value; public T value; }
trait Read {
    /// A required field.
    i32 count;
    i32 read(self);
}
enum Shape as u8 { Round(i32), Flat, bool filled(self) => true; }
u64 total<u64 N> = N;
void take(~i32 t, i64 n, i64! m) {
    Vec2 a = Vec2:make();
    auto c = a;
    Size size = 2;
    u8[1] digit = [0];
    i32[auto] arr = [1, 2, 3];
    for u8 i in 0..10 { i; }
    for auto! j in 0..3u8 { j++; }
}
i32 view(Shape s) => match s { Round(v) => v; Flat => 0; };
i32 granted(Shape! s) => match s! { Round(w) => w; Flat => 0; };
i32 move(~Shape s) => match ~s { Round(k) => k; Flat => 0; };
i32 temporary() => match Shape:Round(5) { Round(p) => p; Flat => 0; };
void broken() { missing; }"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(any(item["code"] == "type.unknown-name" for item in issues), repr(issues))
        layouts = {"Size": (8, 8), "Vec2": (4, 4), "Shape": (8, 4)}
        for snippet, word, signature in (
            ("module geo", "geo", "module geo"), ("type Size", "Size", "type Size = u64"),
            ("u64 limit", "limit", "export (global) u64 limit"), ("Vec2 a", "Vec2", "type Vec2"),
            ("reset(self!)", "reset", "void Vec2:reset(self!)"), ("self.x", "self", "(view) Vec2! self"),
            ("self.x", "x", "(field) i32 Vec2:x"), ("Vec2:make()", "make", "Vec2 Vec2:make()"),
            ("type Box", "Box", "type Box<type T>"), ("type T", "T", "type T"),
            ("get(self)", "get", "T Box<T>:get(self)"), ("trait Read", "Read", "trait Read"),
            ("read(self)", "read", "i32 Read:read(self)"), ("enum Shape", "Shape", "enum Shape as u8"),
            ("Round(i32)", "Round", "(variant) Shape:Round(i32)"), ("filled(self)", "filled", "bool Shape:filled(self)"),
            ("total<u64", "total", "(comptime) u64 total<u64 N>"), ("u64 N", "N", "(comptime) u64 N"),
            ("take(~", "take", "void take(~i32 t, i64 n, i64! m)"), ("~i32 t", "t", "(local) ~i32 t"),
            ("i64 n", "n", "(view) i64 n"), ("i64! m", "m", "(view) i64! m"),
            ("Vec2 a", "a", "(local) Vec2 a"), ("c = a", "c", ("(local) auto c", "auto = Vec2")),
            ("auto c", "auto", "auto = Vec2"), ("size = 2", "size", ("(local) Size size", "Size = u64")),
            ("digit =", "digit", "(local) u8[1] digit"), ("arr =", "arr", ("(local) i32[auto] arr", "auto = 3")),
            ("auto] arr", "auto", "auto = 3"), ("i in 0", "i", "(view) u8 i"),
            ("j++", "j", ("(view) auto! j", "auto = u8")), ("=> v;", "v", ("(view) auto v", "auto = i32")),
            ("=> w;", "w", ("(view) auto! w", "auto = i32")), ("=> k;", "k", ("(local) auto k", "auto = i32")),
            ("=> p;", "p", ("(local) auto p", "auto = i32")),
        ):
            exact(client, path, code, snippet, word, signature, layout=layouts.get(word))
        exact(client, path, code, "i32 count", "count", "(field) i32 Read:count", "A required field.")


def hover_sections(compiler: Path, root: Path) -> None:
    path = root / "hover_sections.aoo"
    code = ('import std:io:print;\nimport module std:io;\nimport std:panic;\n'
            'i32 main() { print("Hello, World!\\n"); return 0; }')
    declaration = ("import void std:io:print<u8[auto]... Pieces, Printable... Ts>(Ts... args) "
                   "if piecesLenValid<Pieces:len, Ts:len>")
    details = "Pieces = (pack)\nTs = (pack u8[14])\nargs:len = 1"
    print_docs = (
        "Writes to standard output without appending a newline.\n\n"
        "- Ordinary arguments concatenate, with no separator. A formatted string interleaves its literal text and argument displays.\n"
        "- The Windows console decodes UTF-8 across display fragments. Redirection keeps the byte stream and the standard stream's newline convention.\n"
        "- Output errors are not reported to the caller.\n"
        "\n"
        "```aoo\n"
        "import std:io:{print, println};\n"
        "print(\"count=\", 3u8);\n"
        "println();\n"
        "// stdout: count=3\n"
        "```"
    )
    io_docs = "Buffered byte input and output, standard streams, and byte sources and destinations."
    panic_docs = (
        "Reports a fatal error to standard error and terminates the process.\n\n"
        "Flushes standard output and writes `panic: ` followed by the message and a newline. No stack unwinding occurs.\n"
        "\n"
        "```aoo\n"
        "// standalone\n"
        "import std:panic;\n"
        "i32 main() { panic(\"invalid state\"); }\n"
        "// stderr: panic: invalid state\n"
        "// exit: nonzero\n"
        "```"
    )
    for plaintext in (False, True):
        with server(compiler, root, capabilities=None if plaintext else MARKDOWN) as client:
            client.open(path, code)
            check(not client.diagnostics(path), "valid hover example has diagnostics")
            exact(client, path, code, 'print("', "print", (declaration, details), print_docs,
                  plaintext=plaintext)
            exact(client, path, code, "module std:io", "io", "import module std:io", io_docs, plaintext=plaintext)
            exact(client, path, code, "std:panic", "panic", "import ^ std:panic(u8[] message)", panic_docs,
                  plaintext=plaintext)