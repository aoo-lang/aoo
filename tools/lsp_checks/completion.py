from __future__ import annotations

import json
import re
from pathlib import Path

from lsp_checks.client import Client, Message, server
from navigation_checks.support import definition, hover, span
from test_frontend import ROOT, check, run

CAPABILITIES: Message = {"textDocument": {
    "completion": {"completionItem": {"snippetSupport": True}},
    "hover": {"contentFormat": ["markdown"]},
}}


def mark(source: str) -> tuple[str, Message]:
    where = source.index("¦")
    line = source.count("\n", 0, where)
    column = len(source[source.rfind("\n", 0, where) + 1:where].encode("utf-16-le")) // 2
    return source.replace("¦", "", 1), {"line": line, "character": column}


def offset(text: str, where: Message) -> int:
    lines = text.splitlines(keepends=True)
    line, column = where["line"], where["character"]
    if line == len(lines):
        return len(text)
    line_bytes = lines[line].encode("utf-16-le")
    index = len(line_bytes[:column * 2].decode("utf-16-le"))
    return sum(map(len, lines[:line])) + index


def apply(text: str, item: Message) -> str:
    edits = [item["textEdit"], *item.get("additionalTextEdits", [])]
    replacements = []
    for edit in edits:
        insert = edit["newText"]
        if item.get("insertTextFormat") == 2 and edit is edits[0]:
            insert = re.sub(r"\$\{\d+:([^}]+)\}", r"\1", insert)
            insert = re.sub(r"\$\{\d+\}|\$\d+", "", insert)
        replacements.append((offset(text, edit["range"]["start"]), offset(text, edit["range"]["end"]), insert))
    for start, end, insert in sorted(replacements, reverse=True):
        text = text[:start] + insert + text[end:]
    return text


class Editor:
    def __init__(self, client: Client, path: Path):
        self.client = client
        self.path = path
        self.version = 1
        client.open(path, "i32 main() => 0;")

    def at(self, source: str, method: str, **params: Message) -> tuple[str, Message | None]:
        text, position = mark(source)
        self.version += 1
        self.client.edit(self.path, self.version, text)
        result: Message | None = self.client.request(
            method, textDocument={"uri": self.path.as_uri()}, position=position, **params)
        return text, result

    def completion(self, source: str, want: set[str], reject: set[str] | frozenset[str] = frozenset()) -> tuple[str, dict[str, Message]]:
        text, result = self.at(source, "textDocument/completion")
        items: dict[str, Message] = {item["label"]: item for item in (result or {}).get("items", [])}
        check(want <= items.keys() and not reject.intersection(items),
              f"{source}\nmissing {want - items.keys()}, unexpected {reject.intersection(items)}, items {list(items)}")
        return text, items


def completion(compiler: Path, root: Path) -> None:
    main = root / "main.aoo"
    lib = root / "lib.aoo"
    deep = root / "deep.aoo"
    header = root / "native.h"
    main.write_text("i32 main() => 0;", encoding="utf-8")
    lib.write_text("""module lib;
/// Returns a constant.
export u8 available() => 1;
export u8 existing() => 2;
u8 privateValue() => 3;
export trait Measure { u8 measure(self); }
export type Item { public u8 value; }
trait Measure in Item { u8 measure(self) => self.value; }
""", encoding="utf-8")
    deep.write_text("module lib:deep; export u8 deepItem() => 4;", encoding="utf-8")
    header.write_text("unsigned char native_count(void);\n", encoding="utf-8")
    args = [main.name, lib.name, deep.name, header.name, "--no-std"]
    declared = """import lib:existing;
type Point { public u8 coordinate; private: u8 hidden; }
u8 choose(u8 left, u8 right) => left + right;
"""
    with server(compiler, root, [{"name": "edit", "arguments": args}], capabilities=CAPABILITIES) as client:
        editor = Editor(client, main)
        for source in (
            "void inspect(Point point) { point.coo¦rdinate; }",
            "void inspect(Point point) { point.¦\n u8 later = point.coordinate; }",
            "void inspect(Point* point) { point->¦; }",
        ):
            text, items = editor.completion(declared + source, {"coordinate"}, {"hidden", "existing", "later"})
            if "coordinate;" in source:
                updated = apply(text, items["coordinate"])
                check("point.coordinate;" in updated, updated)
        editor.completion(declared + "void _f(u8 parameter) { u8 first = 0; ¦; u8 later = 0; }",
                          {"parameter", "first", "Point", "choose"}, {"later", "privateValue"})
        editor.completion(declared + "void _f(u8 outer) { auto _fn = [u8 captured = outer] void() { ¦; }; }",
                          {"captured"}, {"outer"})
        editor.completion(declared + "void _f() { u8 ¦ = 1; }", set(), {"Point", "choose", "u8", "existing"})
        editor.completion(declared + "void _f() { // cho¦ose\n }", set(), {"choose"})
        editor.completion(declared + "void _f() { u8[] _s = \"cho¦ose\"; }", set(), {"choose"})
        editor.completion(declared + "void _f() { auto _s = f\"{cho¦ose(1, 2)}\"; }", {"choose"})
        editor.completion(declared + "void _f() { u8 _n = 1¦2; }", set(), {"choose", "Point"})
        editor.completion(declared + "type Alias = Po¦;", {"Point"}, {"choose"})
        editor.completion(declared + "void _f() { choose(left := 1, ri¦); }", {"right"}, {"left"})
        editor.completion("import module lib; void _f() { lib:¦; }", {"available", "existing"}, {"privateValue"})
        editor.completion("import lib:av¦;", {"available"}, {"privateValue"})
        editor.completion("import lib:{existing, deep:¦};", {"deepItem"}, {"existing", "available"})
        editor.completion("import lib:available as ¦;", set(), {"available", "existing", "deep"})
        editor.completion("module facade; export lib:¦;", {"available", "existing", "deep"}, {"privateValue"})
        editor.completion("module facade; public u8 pubItem = 1; u8 privItem = 2; export module:¦;", {"pubItem"}, {"privItem", "lib"})
        editor.completion("import \"C\":native_¦;", {"native_count"})
        editor.completion("void _f() { #ta¦; }", {"#target"}, {"#error"})
        editor.completion("usize _f() => u8:type:si¦;", {"size"}, {"align"})
        editor.completion("void _f(u8[] slice) { slice.le¦; }", {"len"})
        editor.completion("type Pair { public u8 a; public u8 byte; } void _f() { Pair _p = {a = 1, by¦}; }",
                          {"byte"}, {"a"})
        editor.completion("enum Color { Red, Blue } Color _f() => Re¦;", {"Red"}, {"Blue"})
        editor.completion("trait Read { u8 read(self); } u8 _f<Read T>(T value) => value.re¦;",
                          {"read"})
        editor.completion(declared + "void _f<type T>(T point) { if T == Point { point.co¦; } }", {"coordinate"}, {"hidden"})
        _, values = editor.completion(declared + "void _f() { u8(u8,u8) _value = cho¦; }", {"choose"})
        check(values["choose"]["textEdit"]["newText"] == "choose", repr(values))
        _, places = editor.completion("void touch(u8! value) { value = 1; } void _f() { u8! place = 0; touch(pla¦); }", {"place"})
        check(places["place"]["textEdit"]["newText"] == "place!", repr(places))
        text, items = editor.completion(declared + "u8 _f() => av¦;", {"available"}, {"privateValue"})
        item = items["available"]
        resolved: Message = client.request("completionItem/resolve", **item)
        check("Returns a constant." in resolved["documentation"]["value"], repr(resolved))
        amended = apply(text, item)
        check("import lib:{existing, available};" in amended and "=> available();" in amended, amended)
        verified = run(compiler, lib, "--literal-code", amended, "--emit", "types")
        check(verified.returncode == 0, verified.stderr.decode())
        text, items = editor.completion("import lib:Item; u8 _f(Item value) => value.me¦;", {"measure"})
        amended = apply(text, items["measure"])
        check("import lib:{Item, Measure};" in amended and "value.measure()" in amended, amended)
        verified = run(compiler, lib, "--literal-code", amended, "--emit", "types")
        check(verified.returncode == 0, verified.stderr.decode())
        for source, label, insert_after in (
            (declared + "u8 _f(Point point) => point.coo¦rdinate;", "coordinate", ""),
            (declared + "type Alias = Po¦;", "Point", ""),
            (declared + "u8 _f() => choose(left := 1, ri¦);", "right", "2"),
            ("import module lib; u8 _f() => lib:av¦;", "available", ""),
            ("import lib:av¦;", "available", ""),
            ("import lib:{existing, deep:deepI¦};", "deepItem", ""),
            ("module facade; export lib:av¦;", "available", ""),
            ("module facade; public u8 pubItem = 1; export module:pub¦;", "pubItem", ""),
            ("import \"C\":native_¦;", "native_count", ""),
            ("usize _f() => u8:type:si¦;", "size", ""),
            ("type Pair { public u8 a; public u8 byte; } Pair _f() => {a = 1, by¦};", "byte", "2"),
            ("enum Color { Red, Blue } Color _f() => Re¦;", "Red", ""),
        ):
            text, items = editor.completion(source, {label})
            selected = items[label]
            selected["textEdit"]["newText"] += insert_after
            amended = apply(text, selected)
            verified = run(compiler, lib, deep, header, "--literal-code", amended, "--emit", "types")
            check(verified.returncode == 0, (source, amended, verified.stderr.decode()))
        text, items = editor.completion(declared + "void _f(¦) {}", set(), {"choose", "available"})
        _, items = editor.completion(declared + "void _f() { ¦; }", {"for condition", "for iteration", "if condition"} )
        for label in ("for condition", "for declaration", "for iteration", "for range", "for counter", "for infinite",
                      "if condition", "if declaration", "lambda"):
            replacement = items[label]["textEdit"]["newText"]
            plain = re.sub(r"\$\{\d+:([^}]+)\}", r"\1", replacement)
            plain = re.sub(r"\$\{\d+\}|\$\d+", "", plain)
            form = f"void _f() {{ {plain}; }}" if label == "lambda" else f"void _f() {{ {plain} }}"
            parsed = run(compiler, "--literal-code", form, "--emit", "ast")
            check(parsed.returncode == 0, (label, parsed.stderr.decode()))
        text, items = editor.completion("¦", {"main", "type", "enum", "trait", "trait implementation"})
        for label in ("main", "type", "enum", "trait", "trait implementation"):
            parsed = run(compiler, "--literal-code", apply(text, items[label]), "--emit", "ast")
            check(parsed.returncode == 0, (label, parsed.stderr.decode()))
        editor.completion("module lib; ¦", set(), {"main"})
        _, after_main = editor.completion("i32 main() => 0;\n¦", set())
        check(after_main.get("main", {}).get("kind") != 15, repr(after_main.get("main")))
        text, items = editor.completion("enum Color { Red, Green(u8) } void _f(Color color) { ¦ }", {"match color"})
        matched = apply(text, items["match color"])
        check("Red {}" in matched and "Green {}" in matched, matched)
        parsed = run(compiler, "--literal-code", matched, "--emit", "ast")
        check(parsed.returncode == 0, parsed.stderr.decode())

    with server(compiler, root, [{"name": "plain", "arguments": args}]) as client:
        editor = Editor(client, main)
        _, items = editor.completion(declared + "void _f() { cho¦; }", {"choose"}, {"for iteration"})
        check(items["choose"]["textEdit"]["newText"] == "choose()" and items["choose"].get("insertTextFormat") != 2,
              repr(items["choose"]))


def single_import_group(compiler: Path, root: Path) -> None:
    path = root / "imports.aoo"
    path.write_text("i32 main() => 0;", encoding="utf-8")
    with server(compiler, root, [{"name": "imports", "arguments": [path.name]}], capabilities=CAPABILITIES) as client:
        editor = Editor(client, path)
        source, items = editor.completion('import std:io:{print};\nvoid use() { print("hi"); printl¦(); }', {"println"})
        edited = apply(source, items["println"])
        check(edited.splitlines()[0] == "import std:io:{print, println};", edited)
        _, items = editor.completion("import std:io:{*};\nvoid use() { printl¦(); }", {"println"})
        check(not items["println"].get("additionalTextEdits"), repr(items["println"]))
        editor.completion("import std:io:{¦};", {"print", "println"})

        source = "import std:io:{println};\nvoid use() { println(); }"
        version = editor.version + 1
        client.edit(path, version, source)
        issues = client.diagnostics(path, version)
        check(not issues, repr(issues))
        imported = source.index("println")
        hover(client, path.as_uri(), source, imported, "println", "import void std:io:println")
        target = definition(client, path.as_uri(), source, imported)
        output = ROOT / "std/io/print.aoo"
        code = output.read_text("utf-8")
        declared = code.index("println<", code.index("export void println"))
        check(target == {"uri": output.as_uri(), "range": span(code, declared, "println")}, repr(target))


def signature_help(compiler: Path, root: Path) -> None:
    path = root / "calls.aoo"
    path.write_text("i32 main() => 0;", encoding="utf-8")
    source = """/// Adds two values.
u8 add(u8 left, u8 right) => left + right;
u8 choose(bool a, u8 b) => b;
type Box { public u8 get(self, u8 extra) => extra; }
enum Choice { Value(u8), None }
u8 generic<type T, usize N>(T _value) => N as u8;
type Generic<type T> { public T value; }
void consume(u8... bytes, u8 last) { }
"""
    with server(compiler, root, [{"name": "calls", "arguments": [path.name, "--no-std"]}], capabilities=CAPABILITIES) as client:
        editor = Editor(client, path)
        for line, signature, active in (
            ("void _f() { add(¦); }", "add", 0),
            ("void _f() { add(1, ¦); }", "add", 1),
            ("void _f() { add(1, ¦\n}", "add", 1),
            ("void _f() { add(right := ¦); }", "add", 1),
            ("void _f(Box box) { box.get(¦); }", "get", 0),
            ("void _f() { generic<u8, ¦>(1); }", "generic", 1),
            ("void _f() { generic<¦\n}", "generic", 0),
            ("void _f() { generic<u8, ¦\n}", "generic", 1),
            ("void _f() { generic<u8, 3¦\n}", "generic", 1),
            ("void _f() { generic<Generic<u8>, ¦}", "generic", 1),
            ("void _f() { generic<¦(1); }", "generic", 0),
            ("type _Alias = Generic<¦", "Generic", 0),
            ("void _f() { Choice _value = Value(¦); }", "Value", 0),
            ("void _f() { auto fn = [] u8(u8 n) => n; fn(¦); }", "u8", 0),
            ("void _f() { consume(1, 2, ¦); }", "consume", 0),
            ("void _f() { consume(1, last := ¦); }", "consume", 1),
            ("void _f(u8 a, u8 b) { choose(a < b, ¦); }", "choose", 1),
            ("void _f(u8 a, u8 b) { choose(a<b, ¦); }", "choose", 1),
        ):
            _, result = editor.at(source + line, "textDocument/signatureHelp")
            check(bool(result) and result is not None and result.get("activeParameter") == active
                  and signature in result["signatures"][0]["label"], f"{line}: {result!r}")
        for line in ("bool _f(u8 a, u8 b) => a < ¦b;", "bool _f(u8 a) => a<¦", "bool _f() => add(1, 2) < ¦"):
            _, comparison = editor.at(source + line, "textDocument/signatureHelp")
            check(comparison is None, (line, comparison))


def completion_contexts(compiler: Path, root: Path) -> None:
    main, lib, header = (root / name for name in ("main.aoo", "lib.aoo", "native.h"))
    main.write_text("i32 main() => 0;", encoding="utf-8")
    lib.write_text("""module lib;
export u8 one() => 1;
export type String { public u8 byte; }
export type Shared { public u8 value; }
export trait First { u8 same(self); }
export trait Second { u8 same(self); }
trait First in Shared { u8 same(self) => self.value; }
trait Second in Shared { u8 same(self) => self.value; }
export type PublicPack<type T> { public T element; }
export trait PackTrait { u8 packed(self); }
trait PackTrait in PublicPack<type T> { u8 packed(self) => 1; }
""", encoding="utf-8")
    header.write_text("unsigned char NativeCount(void); unsigned char Other(void);", encoding="utf-8")
    preamble = """import module lib;
type Item { public u8 value; }
type Point { public u8 x; public u8 y; }
enum Shade { Dark, Light(u8), Broken(Item) }
trait Measure { u8 measure(self); }
trait Metric = Measure;
u8 choose(u8 left, u8 right) => left;
type Stride { public u8 size; }
"""
    next_lines = (
        "choose(1, 2);", "p.x;", "lib:one();", "param = 2;", "p.x = 2;", "param++;", "*q = 1;",
        "u8 later = 2;", "Point later = {x = 1, y = 2};", "return;", "if true {}", "for {}", "match shade { else {} };",
        "auto later = 0;", "{}", "~p;", "(choose(1, 2));",
    )
    contexts = {
        "function": "void _f(u8! param, Point! p, u8* q, Shade shade) {\nBODY\n}",
        "lambda": "void _f() { auto _fn = [] void(u8! param, Point! p, u8* q, Shade shade) {\nBODY\n}; }",
        "if": "void _f(u8! param, Point! p, u8* q, Shade shade) { if true {\nBODY\n} }",
        "for": "void _f(u8! param, Point! p, u8* q, Shade shade) { for {\nBODY\n} }",
        "match": "void _f(u8! param, Point! p, u8* q, Shade shade) { match shade { Dark {\nBODY\n} else {} }; }",
        "method": "type Owner { void _f(self, u8! param, Point! p, u8* q, Shade shade) {\nBODY\n} }",
        "destructor": "type Owner { ~self { u8! param = 0; Point! p = {}; u8* q = &param; Shade shade = Dark;\nBODY\n} }",
        "parametric": "void _f<type T>(T _unused, u8! param, Point! p, u8* q, Shade shade) {\nBODY\n}",
    }
    args = [main.name, lib.name, header.name, "--no-std"]
    count = 0
    with server(compiler, root, [{"name": "contexts", "arguments": args}], capabilities=CAPABILITIES) as client:
        editor = Editor(client, main)

        def complete(source: str, wanted: set[str], rejected: set[str] | frozenset[str] = frozenset()) -> tuple[str, dict[str, Message]]:
            nonlocal count
            count += 1
            return editor.completion(source, wanted, rejected)

        # Behavior at a new statement is independent of the next statement's first token.
        for wrapper in contexts.values():
            for following in next_lines:
                for trivia in ("\n", "\n\n", "\n// Next statement.\n"):
                    complete(preamble + wrapper.replace("BODY", "par¦" + trivia + following), {"param"}, {"later"})
            complete(preamble + wrapper.replace("BODY", "¦"), {"param", "choose", "Point", "u8", "return"}, {"later"})
            complete(preamble + wrapper.replace("BODY", "pa¦ram;"), {"param"}, {"Point"})
            complete(preamble + wrapper.replace("BODY", "Poi¦ later = {x = 1, y = 2};"), {"Point"}, {"param", "return"})

        # Imports, exports and declaration parameter lists cannot be placed in
        # these bodies. A local type or trait alias supplies a type position.
        # A missing right delimiter applies to argument and initializer forms.
        for wrapper in contexts.values():
            for source, wanted, rejected in (
                ("p.¦;", {"x", "y"}, {"param"}),
                ("p.¦", {"x", "y"}, {"return"}),
                ("p.¦\nchoose(1, 2);", {"x", "y"}, {"choose"}),
                ("p.¦\n*q = 1;", {"x", "y"}, {"param"}),
                ("u8 sample = par¦\n*q = 1;", {"param"}, {"q"}),
                ("return par¦\n*q = 1;", {"param"}, {"q"}),
                ("u8 sample = choose(par¦\n * 2, 1);", {"param"}, {"q"}),
                ("p.¦x;", {"x"}, {"param"}),
                ("(&p)->¦;", {"x", "y"}, {"param"}),
                ("lib:¦;", {"one", "String"}, {"param"}),
                ("lib:on¦e();", {"one"}, {"String"}),
                ("#ta¦;", {"#target"}, {"#error"}),
                ("#¦;", {"#target"}, {"param"}),
                ("choose(1, ri¦)", {"right"}, {"left"}),
                ("choose(1, ri¦", {"right"}, {"left"}),
                ("choose(1, ¦);", {"right"}, {"return", "for"}),
                ("Point point = {¦};", {"x", "y"}, {"param", "for"}),
                ("Point point = {x = 1, ¦};", {"y"}, {"x"}),
                ("Point point = {x = 1, y¦}", {"y"}, {"x"}),
                ("Shade value = Li¦;", {"Light"}, {"Dark"}),
                ("Shade value = ¦;", {"Light", "Dark", "Broken"}, {"return"}),
                ("type Alias = Poi¦;", {"Point"}, {"choose"}),
                ("trait Alias = Me¦;", {"Measure", "Metric"}, {"choose", "Point"}),
            ):
                complete(preamble + wrapper.replace("BODY", source), wanted, rejected)

        for source, want, reject in (
            ("type Q { public:\nPoi¦\n}", {"Point"}, {"choose", "return"}),
            ("type Q { private:\nPoi¦\n}", {"Point"}, {"choose", "return"}),
            ("public:\nPoi¦", {"Point"}, {"return"}),
            ("void _f() { 'loop: ¦ }", {"if", "for"}, {"public"}),
            ("void _f() { lib:\ncho¦; }", {"choose"}, {"one"}),
            ("void _f() { lib: /*comment*/ cho¦; }", {"choose"}, {"one"}),
            ("void _f(Shade s) { match s { Light(num) { choose(nu¦, 2); } else {} }; }", {"num"}, {"choose"}),
            ("void _f(Shade s) { match s { Dark {} Broken(item) { item.¦ } else {} }; }", {"value"}, {"return"}),
            ("void _f(Shade s) { match s { Dark { choose(1, 2) } Broken(item) { item.¦; } else {} }; }", {"value"}, {"return"}),
            ("u8 _f(Shade s) => choose(match s { Broken(item) => item.¦; else => 1; }, 2);", {"value"}, {"return"}),
            ("void _f(Shade s) { match s { Dark {}\n¦\n}; }", {"Light", "Broken", "else"}, {"Dark", "return", "for"}),
            ("void _f(Shade s) { match s { Li¦(num) {} else {} }; }", {"Light"}, {"else"}),
            ("void _f(u8 value) { match value { ¦ {} }; }", {"value"}, {"for", "return", "for range"}),
            ("void _f<Me¦ T>(T value) {}", {"Measure", "Metric"}, {"choose"}),
            ("type _P<¦ T> { public T v; }", {"Measure", "Metric", "usize", "type", "enum", "trait"}, {"choose", "return"}),
            ("¦", {"import", "export", "public", "private", "type", "enum", "trait", "if", "module"},
             {"return", "break", "continue", "yield", "for", "match", "true", "false", "dup", "else"}),
            ("type Q { ¦ }", {"public", "private", "trait", "op", "dup"}, {"return", "for", "true", "for range"}),
            ("enum E { First, ¦ }", {"public", "private", "trait", "op", "dup", "else"}, {"return", "for", "true"}),
            ("void _f() { ¦; }", {"if", "for", "match", "return", "type", "trait", "true", "false", "void", "dup"}, {"break", "continue", "yield", "public"}),
            ("void _f() { for { ¦; } }", {"break", "continue", "return"}, {"yield", "public"}),
            ("void _f() { for { auto _fn = [] void() { ¦; }; } }", {"return", "true"}, {"break", "continue", "yield"}),
            ("u8 _f() => ¦;", {"if", "match", "true", "false", "void", "dup"}, {"return", "for", "public"}),
            ("u8 _f(bool b) => if (b) { ¦; } else 0;", {"break"}, {"continue", "yield"}),
            ("u8~>void _f() { ¦; }", {"yield", "return"}, {"break", "continue"}),
            ("type Generator = u8~>void; Generator _f() { ¦; }", {"yield", "return"}, {"break", "continue"}),
            ("void _f(Shade shade) { match shade { Dark { ¦; } else {} }; }", {"return"}, {"break", "continue"}),
            ("void _f() { if true {} el¦ }", {"else"}, {"return"}),
            ("void _f(u8*? ptr) { auto _p = ptr el¦; }", {"else"}, {"return"}),
            ("import \"C\":nativec¦;", {"NativeCount"}, {"choose"}),
            ("import \"C\":{Other, nativec¦};", {"NativeCount"}, {"choose", "Other"}),
            ("void _f() { stri¦; }", {"Stride"}, {"choose"}),
            ("void _f() { STRI¦; }", {"Stride"}, {"choose"}),
        ):
            complete(preamble + source, want, reject)

        _, at_match = complete(preamble + "void _f(Shade s) { match s { Dark {} ¦ }; }", {"Light"})
        check(at_match["Light"]["textEdit"]["newText"] == "Light($1) {$0}", repr(at_match))
        _, at_pattern = complete(preamble + "void _f(Shade s) { match s { Li¦(num) {} }; }", {"Light"})
        check(at_pattern["Light"]["textEdit"]["newText"] == "Light", repr(at_pattern))
        _, in_module = complete("module local; u8 _f() => mo¦;", {"module"})
        check(in_module["module"]["textEdit"]["newText"] == "module:", repr(in_module))
        trait_source = """trait Tr { u8 foo(self); u8 yes(self) if true; u8 no(self) if false; u8 later<usize N>(self) if N == 1; }
type P<type T> { public T v; public u8 own(self) if true => 1; public u8 nope(self) if false => 1;
public u8 generic<usize N>(self) if N == 1 => 1; public u8 some(self) if T == u8 => 1; }
trait Tr in P<type T> { u8 foo(self) => 1; u8 yes(self) => 1; u8 later<usize N>(self) => 1; }
trait Tr in type T[] { u8 foo(self) => 1; u8 yes(self) => 1; u8 later<usize N>(self) => 1; }
"""
        for suffix, wanted in (
            ("void _f<type T>(P<T> w) { w.¦; }", {"v", "foo", "yes", "later", "own", "generic"}),
            ("void _f<type T>(P<T>* w) { w->¦; }", {"v", "foo", "yes", "later", "own", "generic"}),
            ("void _f<type T>(T[] w) { w.¦; }", {"foo", "yes", "later", "len"}),
            ("void _f(P<u8> w) { w.¦; }", {"foo", "yes", "later", "own", "generic", "some"}),
            ("void _f<type T>(T w) { w.¦; }", set()),
        ):
            reject = {"no", "nope"} | ({"some"} if "some" not in wanted else set())
            if not wanted:
                reject |= {"v", "foo", "yes", "later", "own", "generic"}
            complete(trait_source + suffix, wanted, reject)
        complete(trait_source.replace("public T v;", "public T v; void _inspect(self) { self.¦; }"),
                 {"v", "foo", "own", "generic"}, {"nope", "some"})
        _, hidden = complete("import lib:PublicPack; void _f<type T>(PublicPack<T> w) { w.pa¦; }", {"packed"})
        check("import lib:{PublicPack, PackTrait};" in apply("import lib:PublicPack; void _f<type T>(PublicPack<T> w) { w.pa; }",
                                                             hidden["packed"]), repr(hidden))
        conditional = """trait Eligible {}
trait Conditional { u8 offer(self); }
type Record<type T> { public T data; public u8 own(self) if Eligible in T => 1; }
trait Conditional in Record<type T> if Eligible in T { u8 offer(self) => 1; }
"""
        for suffix, wanted, rejected in (
            ("void _f<type T>(Record<T> w) { w.¦; }", {"data"}, {"own", "offer"}),
            ("void _f<Eligible T>(Record<T> w) { w.¦; }", {"data", "own", "offer"}, set()),
            ("void _f<type T>(Record<T> w) { if Eligible in T { w.¦; } }", {"data", "own", "offer"}, set()),
        ):
            complete(conditional + suffix, wanted, rejected)
        complete("""type Box<type T> {
    public T item;
    public u8 present(self) if T == u8 => 1;
    public u8 absent(self) if T == u16 => 1;
}
void _f<type T>(Box<T> value) { if T == u8 { value.¦; } }
""", {"present", "item"}, {"absent"})
        complete("""type Box { public u8 present() if true => 1; public u8 absent() if false => 1; }
u8 _f() => Box:¦;
""", {"present"}, {"absent"})

        for before, after in (
            ("// License terms.\n\n/// Describes the function.\nu8 _f() => on¦;\n",
             "// License terms.\n\nimport lib:one;\n\n/// Describes the function.\nu8 _f() => one();\n"),
            ("/// Describes the function.\nu8 _f() => on¦;\n",
             "import lib:one;\n\n/// Describes the function.\nu8 _f() => one();\n"),
            ("module local;\n\nu8 _f() => on¦;\n",
             "module local;\n\nimport lib:one;\n\nu8 _f() => one();\n"),
            ("import module lib; // Module access.\n\nu8 _f() => on¦;\n",
             "import module lib; // Module access.\nimport lib:one;\n\nu8 _f() => one();\n"),
            ("import module lib;\nu8 _f() => on¦;\n",
             "import module lib;\nimport lib:one;\n\nu8 _f() => one();\n"),
        ):
            text, items = complete(before, {"one"})
            actual = apply(text, items["one"])
            check(actual == after, (actual, after))
            verified = run(compiler, lib, "--literal-code", actual, "--emit", "types")
            check(verified.returncode == 0, verified.stderr.decode())
        _, same = editor.at("import lib:Shared; u8 _f(Shared value) => value.sa¦;", "textDocument/completion")
        duplicates = [i for i in same["items"] if i["label"] == "same"]
        check(len(duplicates) == 2 and all(any(trait in item["detail"] for item in duplicates) for trait in ("First", "Second"))
              and all("lib" in item["detail"] for item in duplicates), repr(duplicates))
    print(f"{count} completion context combinations plus distinct trait imports")


def completion_reflection_and_types(compiler: Path, root: Path) -> None:
    main = root / "main.aoo"
    main.write_text("i32 main() => 0;", encoding="utf-8")
    preamble = """type Point { public u8 x; public u8 y; }
enum E as u8 { A, B(u8) }
enum R { Good(u8), else: No, Bad }
R rr() => No;
u8 choose(u8 a, u8 b) => a;
type Box<type T> { public T value; }
type Row<type... Ts> [public Ts... items;]
type Callback = [u8] u8(u8);
"""
    pack = {"len"}
    field = {"name", "offset", "Type", "index", "is_named", "is_public", "has_default", "default_value"}
    variant = {"tag", "PayloadType", "name"}
    argument = {"index", "parameter_index", "is_type", "is_trait", "is_value", "Type", "Trait", "value"}
    parameter = {"Type", "index", "is_void_contract"}
    with server(compiler, root, [{"name": "reflection", "arguments": [main.name, "--no-std"]}], capabilities=CAPABILITIES) as client:
        editor = Editor(client, main)
        for source, wanted, insert, tail in (
            ("usize f(u8... xs) => xs:¦;", pack, "len", ""),
            ("usize f<type... Ts>() => Ts:¦;", pack, "len", ""),
            ("usize f(Row<u8, u16> row) => row.items:¦;", pack, "len", ""),
            ("usize f() => Point:type:fields:¦;", pack, "len", ""),
            ("usize f() => E:enum:variants:¦;", pack, "len", ""),
            ("usize f() => Point:type:fields[0]:¦;", field, "offset", ""),
            ("u8 f() => E:enum:variants[1]:¦;", variant, "tag", ""),
            ("void f() { for (auto h in Point:type:fields) { usize _n = h:¦; } }", field, "offset", ""),
            ("void f<type T>() { for (auto h in T:type:fields) { usize _n = h:¦; } }", field, "offset", ""),
            ("usize f<type T>() => T:type:fields:¦;", pack, "len", ""),
            ("usize f<type T>() => T:type:fields[0]:¦;", field, "offset", ""),
            ("usize f<type T>() => T:type:args[0]:¦;", argument, "parameter_index", ""),
            ("usize f() => Box<u8>:type:args[0]:¦;", argument, "parameter_index", ""),
            ("usize f() => Callback:type:params[0]:¦;", parameter, "index", ""),
            ("usize f() => Callback:type:captures[0]:¦;", parameter, "index", ""),
            ("usize f() => Point:type:fields[0]:Type:¦;", {"type"}, "type", ":size"),
            ("usize f(u8... xs) => xs[0]:¦;", {"type"}, "type", ":size"),
        ):
            for prefix in ("", insert[0]):
                text, result = editor.at(preamble + source.replace("¦", prefix + "¦"), "textDocument/completion")
                items = {item["label"]: item for item in (result or {}).get("items", [])}
                expected = {name for name in wanted if name.lower().startswith(prefix.lower())}
                check(items.keys() == expected, (source, prefix, expected, list(items)))
                item = items[insert]
                item["textEdit"]["newText"] += tail
                verified = run(compiler, "--no-std", "--literal-code", apply(text, item), "--emit", "types")
                check(verified.returncode == 0, (source, verified.stderr.decode()))

        builtin = {"u8", "u16", "u32", "u64", "usize", "i8", "i16", "i32", "i64", "isize", "f32", "f64", "bool", "void"}
        for source, prefix, auto, rejected in (
            ("type Q { u8 initial;\n¦\n}", "u", False, {"choose", "rr", "auto"}),
            ("enum Q { First,\n¦\n}", "u", False, {"choose", "rr", "auto"}),
            ("trait Q { u8 existing;\n¦\n}", "u", False, {"choose", "rr", "auto"}),
            ("type Q { u8 initial;\n¦ later; }", "u", False, {"choose", "rr", "auto"}),
            ("¦", "v", True, {"choose", "rr"}),
            ("void f() { for (¦) {} }", "u", True, {"break", "return"}),
            ("void f() { if (¦) {} }", "u", True, {"break", "return"}),
            ("bool f<type T>() => T == ¦;", "u", False, {"auto", "return"}),
        ):
            for start in ("", prefix):
                want = {name for name in builtin if name.startswith(start)}
                if auto and not start:
                    want.add("auto")
                editor.completion(preamble + source.replace("¦", start + "¦"), want, rejected)
        editor.completion(preamble + "type Q { u8 initial;\nu1¦\n}", {"u16"}, {"auto", "choose", "rr"})
        for prefix in ("", "T"):
            editor.completion(preamble + f"type Q<type T> {{\n{prefix}¦\n}}", {"T"}, {"choose", "rr"})
        editor.completion(preamble + "voi¦", {"void"}, {"choose", "rr"})
        editor.completion(preamble + "void f() { for (u1¦) {} }", {"u16"}, {"return"})
        editor.completion(preamble + "void f() { if (u1¦) {} }", {"u16"}, {"return"})
        _, order = editor.at(preamble + "void f(u8 userValue) { auto result = ¦; }", "textDocument/completion")
        labels = [item["label"] for item in order["items"]]
        check(labels.index("userValue") < labels.index("Point") < labels.index("u8"), labels)

        editor.completion(preamble + "void f() { auto result = rr() else match { ¦ }; }", {"No", "Bad", "else"}, {"Good"})
        editor.completion(preamble + "void f(R r) { match r { ¦ }; }", {"Good", "No", "Bad", "else"})
        for start in ("", "y"):
            editor.completion(preamble + "void f(R r) {\nmatch r {\nGood(n) {\nPoint p = {x = 1, "
                              + start + "¦\n}\nelse {}\n};\n}", {"y"}, {"x", "r", "choose", "else"})
    print("32 applied reflection and pack completions compile, plus builtin, match and initializer checks")


def standard_completion_conditions(compiler: Path, root: Path) -> None:
    main = root / "main.aoo"
    main.write_text("i32 main() => 0;", encoding="utf-8")
    with server(compiler, root, [{"name": "std", "arguments": [main.name]}], capabilities=CAPABILITIES) as client:
        editor = Editor(client, main)
        prefix = "import std:container:Array;\n"
        editor.completion(prefix + "void _f(Array<u8> list) { auto m = (in list).ma¦; }", {"map"})
        editor.completion(prefix + "void _f(Array<u8> list) { auto m = (in list).fi¦; }", {"filter"})
        editor.completion("import std:reflection:{¦};",
                          {"TypeName", "hasPayload", "typeName", "variantFromName", "variantFromTag", "variantName"},
                          {"writeTrait", "writeType"})
        text, items = editor.completion("void _probe() { typeNa¦; }", {"typeName"})
        check("import std:reflection:typeName;" in apply(text, items["typeName"]), repr(items["typeName"]))


def cursor_lifecycle(compiler: Path, root: Path) -> None:
    main = root / "main.aoo"
    shared = root / "shared.aoo"
    declared = "module shared; export type Box { public u8 before; }"
    source, where = mark("import shared:Box; void _probe(Box box) { box.¦; }\n"
                         + "\n".join(f"u8 _work{i}(u8 n) => n;" for i in range(600)))
    shared.write_text(declared, encoding="utf-8")
    main.write_text(source, encoding="utf-8")
    with server(compiler, root, [{"name": "cursor", "arguments": [main.name, shared.name, "--no-std"]}], unused=True) as client:
        client.open(shared, declared)
        client.open(main, source)
        request: Message = {"textDocument": {"uri": main.as_uri()}, "position": where}

        def receive(request_id: str) -> Message:
            while True:
                packet = client.inbox.get(timeout=client.timeout)
                if isinstance(packet, Exception):
                    raise packet
                if "id" not in packet:
                    continue
                check(packet["id"] == request_id, repr(packet))
                return packet

        def cancelled(request_id: str) -> None:
            packet = receive(request_id)
            check(packet.get("error", {}).get("code") == -32800, repr(packet))

        def interrupt(request_id: str, method: str, params: Message) -> None:
            frames = []
            for message in ({"method": "textDocument/completion", "params": request, "id": request_id},
                            {"method": method, "params": params}):
                body = json.dumps({"jsonrpc": "2.0", **message}).encode()
                frames.append(f"Content-Length: {len(body)}\r\n\r\n".encode() + body)
            client.channel.write(b"".join(frames))
            client.channel.flush()

        interrupt("cancel", "$/cancelRequest", {"id": "cancel"})
        cancelled("cancel")
        interrupt("move", "aoo/cursorMoved", {"uri": main.as_uri(), "position": {"line": where["line"], "character": 0}})
        cancelled("move")
        interrupt("edit", "textDocument/didChange", {"textDocument": {"uri": main.as_uri(), "version": 2},
                   "contentChanges": [{"text": source + "\n// Changed"}]})
        cancelled("edit")
        interrupt("shared", "textDocument/didChange", {"textDocument": {"uri": shared.as_uri(), "version": 2},
                   "contentChanges": [{"text": declared.replace("before", "after")}]})
        cancelled("shared")
        current: Message = client.request("textDocument/completion", **request)
        labels = {item["label"] for item in current["items"]}
        check("after" in labels and "before" not in labels, repr(current))
        interrupt("close", "textDocument/didClose", {"textDocument": {"uri": main.as_uri()}})
        cancelled("close")