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
        editor.completion(declared + "void _f() { choose(left := 1, ri¦); }", {"right :="}, {"left :="})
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
            (declared + "u8 _f() => choose(left := 1, ri¦);", "right :=", "2"),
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
        editor.completion("import std:in¦;", {"internal"})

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
                ("choose(1, ri¦)", {"right :="}, {"left :="}),
                ("choose(1, ri¦", {"right :="}, {"left :="}),
                ("choose(1, ¦);", {"right :="}, {"return", "for"}),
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


def enum_body_completion(editor: Editor, compiler: Path) -> None:
    for source, expected in (
        ("enum E { ¦ }", ["dup"]),
        ("enum E { d¦ }", ["dup"]),
        ("enum E { ¦ A, B }", ["dup"]),
        ("enum E { dup = auto; ¦ }", []),
        ("enum E { dup = auto; d¦ }", []),
        ("enum E<type T> { dup = auto if T:type:dup_auto; ¦ A(T), B }", []),
    ):
        text, result = editor.at(source, "textDocument/completion")
        items = (result or {}).get("items", [])
        labels = [item["label"] for item in items]
        check(labels == expected, (source, expected, labels))
        if source == "enum E { d¦ }":
            item = items[0]
            item["textEdit"]["newText"] += " = auto; A, B"
            result = run(compiler, "--emit", "types", "--literal-code", apply(text, item))
            check(result.returncode == 0, result.stderr.decode())

    candidates = []
    for source in ("enum E { dup = auto; First, ¦ Second }", "enum E { First, ¦ Second dup = auto; }"):
        _, result = editor.at(source, "textDocument/completion")
        candidates.append([item["label"] for item in (result or {}).get("items", [])])
    check("else" in candidates[0] and candidates[0] == candidates[1], repr(candidates))


def target_enum_completion(editor: Editor, compiler: Path) -> None:
    def complete(source: str, labels: list[str], *, exact: bool = True) -> tuple[str, dict[str, Message]]:
        text, result = editor.at(source, "textDocument/completion")
        entries = (result or {}).get("items", [])
        actual = [item["label"] for item in entries]
        check((actual if exact else actual[:len(labels)]) == labels, (source, actual, labels))
        return text, {item["label"]: item for item in entries}

    def compile_item(text: str, item: Message) -> str:
        edited = apply(text, item)
        result = run(compiler, "--literal-code", edited, "--emit", "types")
        check(result.returncode == 0, (edited, result.stderr.decode()))
        return edited

    for name, kind, first, second in (
        ("arch", "Arch", "X86_64", "Aarch64"),
        ("os", "Os", "Windows", "Linux"),
        ("c_library", "CLibrary", "Ucrt", "Glibc"),
    ):
        for head in (f"void f() {{ match #target:{name} {{ ", f"void f(#target:{kind} x) {{ match x {{ ",
                     f"void f() {{ auto x = #target:{name}; match x {{ "):
            complete(head + "¦ }; }", [first, second, "else"])
            text, items = complete(head + f"¦ {second} {{}} }}; }}", [first, "else"])
            compile_item(text, items[first])

    for source in (
        "bool f() => #target:os == ¦;",
        "if #target:os == ¦ { void f() {} }",
        "#target:Os f() => ¦;",
        "void take(#target:Os value) {} void f() { take(¦); }",
    ):
        text, items = complete(source, ["Windows", "Linux"], exact=False)
        check(items["Windows"]["kind"] == 20, repr(items["Windows"]))
        compile_item(text, items["Windows"])
    text, items = complete("if (#target:os == W¦) { void f() {} }", ["Windows"])
    compile_item(text, items["Windows"])

    for base in ("#target:Os", "#target:os"):
        text, items = complete(f"#target:Os f() => {base}:¦;", ["Windows", "Linux", "enum", "type"])
        compile_item(text, items["Windows"])
    text, items = editor.completion("void f(#target:Os o) { ma¦; }", {"match o"})
    edited = compile_item(text, items["match o"])
    check("match o {\n\tWindows {}\n\tLinux {}" in edited, edited)

    for prefix in ("W", "Os", "tar"):
        editor.completion(f"void f() {{ auto os = #target:os; {prefix}¦; }}", set(), {"Windows", "Os", "target", "#target"})


def enum_path_completion(editor: Editor, compiler: Path) -> None:
    preamble = """enum A { AA, BB A make() => AA; }
type B = A;
type C = B;
A g() => AA;
enum Generic<type T> {
    First, Second
    usize onlyByte() if T == u8 => 1;
    usize onlyWord() if T == u16 => 2;
}
type M<type T> = Generic<T>;
Generic<u8> byteChoice() => First;
type Identity<type T := A> = T;
type Plain { public usize make() => 1; }
type PlainAlias = Plain;
trait Measure { usize measure(); }
trait MeasureAlias = Measure;
trait Number = u8 | u16;
trait NumberAlias = Number;
bool isEnum<type T> = T:type:is_enum;
"""
    concrete = ["AA", "BB", "make", "enum", "type"]
    abstract = ["enum", "type"]
    type_only = ["type"]
    byte_choices = ["First", "Second", "onlyByte", "enum", "type"]

    def complete(source: str, expected: list[str]) -> tuple[str, dict[str, Message]]:
        text, result = editor.at(source, "textDocument/completion")
        items = (result or {}).get("items", [])
        labels = [item["label"] for item in items]
        check(labels == expected, (source, labels, expected))
        return text, {item["label"]: item for item in items}

    def compile_selection(text: str, item: Message, suffix: str = "", closing: str = "") -> None:
        item["textEdit"]["newText"] += suffix
        edited = apply(text, item) + closing
        verified = run(compiler, "--literal-code", edited, "--emit", "types")
        check(verified.returncode == 0, (edited, verified.stderr.decode()))

    for head, close, expected in (
        ("void f() { auto n = A:", "}", concrete),
        ("void f(A a) { auto n = a:", "}", concrete),
        ("void f(A! a) { auto n = a:", "}", concrete),
        ("enum S { AA, BB void make(self) { auto n = self:", "}}", concrete),
        ("void f() { auto n = g():", "}", concrete),
        ("void f() { auto n = B:", "}", concrete),
        ("void f() { auto n = C:", "}", concrete),
        ("void f(A a) { auto n = type(a):", "}", concrete),
        ("void f() { auto n = type(g()):", "}", concrete),
        ("void f() { auto n = Identity<B>:", "}", concrete),
        ("void f() { auto n = Identity<>:", "}", concrete),
        ("void f() { auto n = M<u8>:", "}", byte_choices),
        ("void f() { auto n = M<u16>:", "}", ["First", "Second", "onlyWord", "enum", "type"]),
        ("void f(M<u8> a) { auto n = a:", "}", byte_choices),
        ("void f() { auto n = byteChoice():", "}", byte_choices),
        ("void f<enum E>(E e) { auto n = E:", "}", abstract),
        ("void f<enum E>(E e) { auto n = e:", "}", abstract),
        ("void f<type T>(T t) if T:type:is_enum { auto n = T:", "}", abstract),
        ("void f<type T>(T t) if T:type:is_enum { auto n = t:", "}", abstract),
        ("void f<type T>() { if T:type:is_enum { auto n = T:", "}}", abstract),
        ("void f<type T>(T! t) { if T:type:is_enum { auto n = t:", "}}", abstract),
        ("void f<type T>(T t) { if T:type:is_enum { auto n = type(t):", "}}", abstract),
        ("void f<type T>() { if T:type:is_enum || T == A { auto n = T:", "}}", abstract),
        ("void f<type T>() { if T == A { auto n = T:", "}}", concrete),
        ("void f<type T>() if isEnum<T> { auto n = T:", "}", abstract),
        ("void f<type T>() { auto n = T:", "}", type_only),
        ("void f<type T>() { if T:type:is_enum || T == u8 { auto n = T:", "}}", type_only),
        ("void f<type T>() { if T:type:is_enum {} else { auto n = T:", "}}", type_only),
        ("void f(u8 n) { auto value = n:", "}", type_only),
        ("void f(A* p) { auto n = p:", "}", type_only),
        ("void f() { auto n = PlainAlias:", "}", ["make", "type"]),
        ("void f() { auto n = Measure:", "}", ["trait", "type"]),
        ("void f() { auto n = MeasureAlias:", "}", ["trait", "type"]),
    ):
        instance = ""
        if head.startswith("void f<") and "enum" in expected:
            argument = "" if ">()" in head else "A:AA"
            instance = f"\nvoid use() {{ f<A>({argument}); }}"
        for after, terminator, closing in (("", ";", close), (";" + close, "", ""), (close, ";", "")):
            text, items = complete(preamble + head + "¦" + after, expected)
            if "enum" in items:
                compile_selection(text, items["enum"], ":variants:len" + terminator, closing + instance)

    for source, label in (
        ("A f() => B:¦;", "AA"),
        ("A f() => B:¦;", "make"),
        ("A f(A a) => type(a):¦;", "AA"),
    ):
        text, items = complete(preamble + source, concrete)
        compile_selection(text, items[label])
    text, items = complete(preamble + "usize f(A a) => a:e¦;", ["enum"])
    compile_selection(text, items["enum"], ":variants:len")
    text, items = complete(preamble + "usize f() => byteChoice(\n):onlyB¦;", ["onlyByte"])
    compile_selection(text, items["onlyByte"])
    text, items = complete(preamble + "bool f() => NumberAlias:¦;", ["trait", "type"])
    compile_selection(text, items["trait"], ":is_named")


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
        enum_path_completion(editor, compiler)
        target_enum_completion(editor, compiler)
        enum_body_completion(editor, compiler)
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


def trait_method_completion(compiler: Path, root: Path) -> None:
    main = root / "main.aoo"
    lib = root / "lib.aoo"
    relay = root / "r.aoo"
    main.write_text("i32 main() => 0;", encoding="utf-8")
    lib.write_text("""module lib;
export type Item { public u8 own(self) => 1; }
public trait Pu { u8 pubMethod(self); }
export trait Ex { u8 expMethod(self); }
trait Private { u8 privateMethod(self); }
trait Pu in Item { u8 pubMethod(self) => 2; }
trait Ex in Item { u8 expMethod(self) => 3; }
trait Private in Item { u8 privateMethod(self) => 4; }
""", encoding="utf-8")
    relay.write_text("module r; export lib:Ex as E;", encoding="utf-8")
    programs = [{"name": "traits", "arguments": [main.name, lib.name, relay.name]}]
    with server(compiler, root, programs, capabilities=CAPABILITIES) as client:
        editor = Editor(client, main)

        def members(source: str) -> tuple[str, list[Message]]:
            text, result = editor.at(source, "textDocument/completion")
            check(result is not None and result["isIncomplete"] is False, repr(result))
            return text, result["items"]

        def names(items: list[Message]) -> list[str]:
            return [item["label"] for item in items]

        def added(item: Message) -> str:
            edit, = item["additionalTextEdits"]
            return edit["newText"]

        for parameter, access in (("u8[]", "s."), ("u8[]*", "s->")):
            text, items = members(f"u8[] _probe({parameter} s) => {access}¦;")
            check(names(items)[:2] == ["len", "ptr"], repr(items))
            by_name = {item["label"]: item for item in items[2:]}
            for label, path in (("trim", "std:text:Text"), ("split", "std:text:Text"), ("hash", "std:Hash"),
                                ("format", "std:format:Display"), ("format_dyn", "std:format:Display")):
                check(added(by_name[label]) == f"import {path};\n\n", repr(by_name[label]))
            fixed = apply(text, by_name["trim"])
            result = run(compiler, "--literal-code", fixed, "--emit", "types", shipped_std=True)
            check(result.returncode == 0, result.stderr.decode())

        _, items = members("void _probe(u8 n) { n.¦; }")
        check(set(names(items)) == {"hash", "format", "format_dyn"} and len(items) == 3, repr(items))
        _, items = members("void _probe(u8[] s) { s.s¦; }")
        check(set(names(items)) == {"split", "startsWith"} and len(items) == 2
              and all(added(item) == "import std:text:Text;\n\n" for item in items), repr(items))
        _, items = members("import std:text:Text;\nvoid _probe(u8[] s) { s.¦; }")
        trim, = [item for item in items if item["label"] == "trim"]
        check("additionalTextEdits" not in trim and names(items).index("trim") < names(items).index("hash"), repr(items))
        _, items = members("import std:text:{String, Text};\nvoid _probe(String s) { s.tr¦; }")
        trim, = [item for item in items if item["label"] == "trim"]
        check("additionalTextEdits" not in trim, repr(items))
        _, items = members("void _probe(u8[3] local) { local.tr¦; }")
        check("trim" not in names(items), repr(items))
        _, slice_items = members("void _probe(u8[] s) { s.¦; }")
        _, literal_items = members('void _probe() { "abc".¦; }')
        check(names(literal_items) == names(slice_items), repr(literal_items))
        trim, = [item for item in literal_items if item["label"] == "trim"]
        check(added(trim) == "import std:text:Text;\n\n", repr(trim))

        for source in ("void _probe() { ¦; }", "type Alias = ¦;"):
            _, result = editor.at(source, "textDocument/completion")
            check(result is not None and result["isIncomplete"] and not {"Text", "Hash", "Display", "Ex"}.intersection(names(result["items"]))
                  and all("additionalTextEdits" not in item for item in result["items"]), repr(result))
        _, items = members("trait Bound { u8 selected(self); } void _probe<Bound T>(T value) { value.¦; }")
        check(names(items) == ["selected"] and "additionalTextEdits" not in items[0], repr(items))

        for module, visible in (("lib", ["own", "expMethod", "pubMethod"]), ("app", ["own", "expMethod"])):
            document = f"module {module};\n\nimport lib:Item;\n\nvoid _probe(Item item) {{ item.¦; }}"
            text, items = members(document)
            check(names(items) == visible, repr(items))
            check("additionalTextEdits" not in items[0] and added(items[1]) == "import r:E;\n", repr(items))
            if module == "lib":
                check(added(items[2]) == "{Item, Pu}", repr(items[2]))
                _, prefixed = members(document.replace("item.¦", "item.pu¦"))
                public, = prefixed
                check(added(public) == "{Item, Pu}" and "import lib:{Item, Pu};" in apply(text, items[2]), repr(public))


def cursor_lifecycle(compiler: Path, root: Path) -> None:
    main = root / "main.aoo"
    shared = root / "shared.aoo"
    declared = "module shared; export type Box { public u8 before; }"
    padding = "\n" + "\n".join(f"u8 _work{i}(u8 n) => n;" for i in range(600))
    source, where = mark("import shared:Box; void _probe(Box box) { box.¦; }" + padding)
    shared.write_text(declared, encoding="utf-8")
    main.write_text(source, encoding="utf-8")
    programs: list[Message] = [{"name": "cursor", "arguments": [main.name, shared.name, "--no-std"]}]
    with server(compiler, root, programs, capabilities=CAPABILITIES) as client:
        client.open(shared, declared)
        client.open(main, source)
        request: Message = {"textDocument": {"uri": main.as_uri()}, "position": where}

        replies: dict[str, Message] = {}
        version = 1

        def receive(request_id: str) -> Message:
            while request_id not in replies:
                packet = client.inbox.get(timeout=client.timeout)
                if isinstance(packet, Exception):
                    raise packet
                if "id" not in packet:
                    continue
                replies[packet["id"]] = packet
            return replies.pop(request_id)

        def cancelled(request_id: str) -> None:
            packet = receive(request_id)
            check(packet.get("error", {}).get("code") == -32800, repr(packet))

        def write(*messages: Message) -> None:
            frames = []
            for message in messages:
                body = json.dumps({"jsonrpc": "2.0", **message}, ensure_ascii=False).encode()
                frames.append(f"Content-Length: {len(body)}\r\n\r\n".encode() + body)
            client.channel.write(b"".join(frames))
            client.channel.flush()

        def completion_request(request_id: str, position: Message = where) -> Message:
            return {"method": "textDocument/completion", "params": {**request, "position": position}, "id": request_id}

        def change(text: str, span: Message | None = None) -> Message:
            nonlocal version
            version += 1
            changes = [{"text": text, "range": span}] if span is not None else [{"text": text}]
            return {"method": "textDocument/didChange", "params": {
                "textDocument": {"uri": main.as_uri(), "version": version}, "contentChanges": changes}}

        def move(position: Message) -> Message:
            return {"method": "aoo/cursorMoved", "params": {"uri": main.as_uri(), "position": position}}

        def interrupt(request_id: str, method: str, params: Message) -> None:
            write(completion_request(request_id), {"method": method, "params": params})

        def result(request_id: str, label: str) -> Message:
            packet = receive(request_id)
            items = {item["label"]: item for item in (packet.get("result") or {}).get("items", [])}
            check(label in items, repr(packet))
            return items[label]

        interrupt("cancel", "$/cancelRequest", {"id": "cancel"})
        cancelled("cancel")
        interrupt("move", "aoo/cursorMoved", {"uri": main.as_uri(), "position": {"line": where["line"], "character": 0}})
        cancelled("move")
        write(completion_request("edit"), change(source + "\n// Changed"))
        result("edit", "before")
        interrupt("shared", "textDocument/didChange", {"textDocument": {"uri": shared.as_uri(), "version": 2},
                   "contentChanges": [{"text": declared.replace("before", "after")}]})
        result("shared", "after")

        for number, (marked, label, letters) in enumerate((
            ("i¦", "import", "mpo"),
            ("void f() { ad¦; }\n/// Adds one.\nu8 addOne() => 1;", "addOne", "dOn"),
            ("import shared:Box; void f(Box box) { box.a¦; }", "after", "fte"),
        )):
            text, cursor = mark(marked + padding)
            for count in (1, 3):
                index = offset(text, cursor)
                edits = [change(text)]
                if number == 0 and count == 3:
                    edits.insert(0, {"method": "workspace/didChangeConfiguration", "params": {"settings": {"programs": programs}}})
                key = f"typing-{number}-{count}"
                edits.append(completion_request(key, cursor))
                for character in letters[:count]:
                    inserted = text[:index] + character + text[index:]
                    edits.append(change(inserted) if count == 3 else change(character, {"start": cursor, "end": cursor}))
                    index += 1
                    cursor = {**cursor, "character": cursor["character"] + 1}
                    edits.append(move(cursor))
                    text = inserted
                write(*edits)
                item = result(key, label)
                if label == "addOne":
                    resolved: Message = client.request("completionItem/resolve", **item)
                    check(resolved.get("documentation", {}).get("value") == "Adds one.", repr(resolved))
                text, cursor = mark(marked + padding)

        for marked, label in (("void f() { add(c¦); } u8 count = 1; u8 add(u8 value) => value;", "count"),
                              ("type Map<type K, type V> {} void f() { Map<¦\n}", "K :=")):
            text, cursor = mark(marked + padding)
            for first in (True, False):
                complete = completion_request(f"complete-{first}", cursor)
                signature = {**complete, "method": "textDocument/signatureHelp", "id": f"signature-{first}"}
                queries = (complete, signature) if first else (signature, complete)
                write(change(text), *queries)
                result(complete["id"], label)
                hints = receive(signature["id"]).get("result")
                check(hints and hints["activeParameter"] == 0, repr(hints))

        before, cursor = mark("import shared:Box; void f(Box box) { box.a¦; }" + padding)
        index = offset(before, cursor)
        write(change(before), completion_request("delete", cursor), change(before[:index-1] + before[index:]))
        cancelled("delete")
        write(change(before), completion_request("operator", cursor), change(before[:index] + "+" + before[index:]))
        cancelled("operator")
        write(change(before), completion_request("replace", cursor), completion_request("newer", cursor))
        cancelled("replace")
        result("newer", "after")
        write(change(source))
        interrupt("close", "textDocument/didClose", {"textDocument": {"uri": main.as_uri()}})
        cancelled("close")


def completion_rules(compiler: Path, root: Path) -> None:
    path = root / "main.aoo"
    path.write_text("i32 main() => 0;", encoding="utf-8")
    library = root / "library.aoo"
    library.write_text("module library; export u8 absent() => 1; export type Imported {}", encoding="utf-8")
    programs: list[Message] = [{"name": "rules", "arguments": [path.name, library.name, "--no-std"]}]
    capabilities = {"textDocument": {"completion": {"completionItem": {"snippetSupport": True, "labelDetailsSupport": True}}}}
    keywords = ("as auto break continue dup else enum export for if import in match module op private public return self trait type void yield"
                " true false").split()
    declarations = """trait Hash {}
type Map<Hash K, type V> {}
type Option<type T> {}
type Satisfies {}
trait Hash in Satisfies {}
trait Hash in u8 {}
type Plain {}
enum Season { Spring, Autumn, Summer }
type Ranked<Season S> {}
type Size = usize;
usize count<usize N>() => N;
usize limit<type T> = 3;
u8 global = 1;
u8 one() => 1;
void nothing() {}
void generic<type T>(T x) {}
void take(u8 port) {}
type Point { public u8 zebra, alpha; public u8 access(self) => 1; }
void use(Point point) {}
"""
    with server(compiler, root, programs, capabilities=capabilities) as client:
        editor = Editor(client, path)

        def items(code: str, trigger: str = "", *, preamble: str = declarations) -> list[Message]:
            params = {"context": {"triggerKind": 2, "triggerCharacter": trigger}} if trigger else {}
            _, answer = editor.at(preamble + code, "textDocument/completion", **params)
            check(answer is not None, code)
            assert answer is not None
            found = answer["items"]
            check([item["sortText"] for item in found] == sorted(item["sortText"] for item in found), repr(found))
            if not found:
                check(answer["isIncomplete"] is False, repr(answer))
            return found

        def order(code: str, expected: list[str], *, trigger: str = "", exact: bool = False) -> list[Message]:
            found = items(code, trigger)
            labels = [item["label"] for item in found]
            check((labels if exact else [label for label in labels if label in expected]) == expected, f"{code}: {labels}")
            return found

        unwrap = """enum Color { Red, Blue }
enum Lookup { Found(Color), else: Missing }
Lookup lookup() => Missing;
void show<type T>(T value) {}
"""
        for code, required, absent in (
            ("void f() { show(lookup() ¦); }", {"else"}, {"return"}),
            ("Color f() => lookup() ¦;", {"else"}, {"return"}),
            ("void f() { show(lookup() else ¦); }", {"return", "match", "Red"}, {"break", "continue"}),
            ("void f() { for { show(lookup() else ¦); } }", {"return", "match", "break", "continue", "Red"}, set()),
            ("void f(bool c) { if (c) show(lookup() ¦); }", {"else"}, {"return"}),
            ("void f(bool c) { if (c) return lookup() ¦; }", set(), {"else"}),
            ("void f() { if lookup() ¦ {} }", set(), {"else"}),
        ):
            labels = {item["label"] for item in items(code, preamble=unwrap)}
            check(required <= labels and not absent & labels, (code, sorted(labels)))

        fields = "type R { " + " ".join(f"public u8 {word}Field;" for word in keywords if word != "yield") + " }\n"
        for word in keywords:
            code = f"void f(R r) {{ r.{word}¦; }}"
            found = items(code, preamble=fields)
            check([item["label"] for item in found] == ([word + "Field"] if word != "yield" else []), f"{code}: {found}")
            if found:
                text, _ = mark(fields + code)
                check(f"r.{word}Field;" in apply(text, found[0]), repr(found[0]))
        for code in ("void f(R* r) { r->in¦; }", "void f() { u8 inner = 1; u8 z = in¦; }"):
            found = items(code, preamble=fields)
            check([item["label"] for item in found] == (["inField"] if "->" in code else ["inner"]), repr(found))
        for code in ("void f(R r) { r.in¦(); }", "void f() { R:in¦; }", "void f() { R:i¦nside; }"):
            found = items(code, preamble="type R { public u8 inspect(self) => 1; public u8 inside() => 2; }\n")
            check([item["label"] for item in found] == (["inspect"] if "r." in code else ["inside", "inspect"]), repr(found))
        order("void f() { u8 iffy = 1; if¦; }", ["iffy", "if", "if condition", "if declaration"], exact=True)
        order("void f() { u8 foreach = 1; for¦; }", ["foreach", "for", "for condition", "for counter", "for declaration",
                                                           "for infinite", "for iteration", "for range"], exact=True)

        order("void f() { Map<¦, u8> value {}; }", ["Satisfies", "u8", "K :=", "Map", "Plain", "Season", "bool"])
        good, chosen = editor.completion(declarations + "void f() { Map<¦, u8> value {}; }", {"Satisfies"}, {"one", "global", "if"})
        compiled = run(compiler, "--emit", "mir", "--literal-code", apply(good, chosen["Satisfies"]))
        check(compiled.returncode == 0, compiled.stderr.decode())
        for tail in ("return 0;", "u8 second = 1;", "}"):
            for prefix, label, selected in (("Map<", "Map", "K :="), ("Map<Satisfies, ", "Map", "V :="),
                                            ("Option<Map<", "Map", "K :="), ("Map<>", "Map", "K :=")):
                marked = prefix + "¦" if not prefix.endswith(">") else prefix[:-1] + "¦>"
                code = f"i32 f() {{ {marked}\n{tail}\n}}"
                order(code, [selected])
                _, signature = editor.at(declarations + code, "textDocument/signatureHelp")
                check(signature and label in signature["signatures"][0]["label"], f"{code}: {signature}")
        for code in ("void f(Map<¦) {}", "Map<¦ f() {...}", "type Owner { Map<¦\n u8 member; }"):
            order(code, ["K :="])
        end_of_declaration = (
            "type Last { public @ }",
            "type Last { public: @ }",
            "type Last<type T> { if (T == u8) { @ } }",
            "type Last [ @ ]",
            "type Last [ u8, @ ]",
            "enum Last { B; @ }",
            "trait Last { @ }",
            "trait Last {} trait Last in u8 { @ }",
            *(prefix + "@" + ending for prefix in ("", "public ", "export ") for ending in ("", "\n")),
        )
        with_string = declarations + "type String {}\ntrait Hash in String {}\n"

        def map_arguments(code: str, active: int, *, trigger: str = "") -> None:
            found = items(code, trigger, preamble=with_string)
            labels = [item["label"] for item in found]
            ordered = (["Satisfies", "String", "u8", "K :=", "Map", "Plain"] if active == 0
                       else ["Map", "Plain", "Satisfies", "String", "u8", "V :="])
            check([label for label in labels if label in ordered] == ordered, f"{code}: {labels}")
            denied = {"one", "global", "generic", "if"} | ({"K :="} if active else set())
            check(not denied.intersection(labels) and all(not label.startswith("__aoo_cursor") for label in labels), f"{code}: {labels}")
            _, caret = mark(with_string + code)
            parameter = found[labels.index("V :=" if active else "K :=")]
            check(parameter["textEdit"]["range"] == {"start": caret, "end": caret}, repr(parameter))
            if not trigger:
                _, tip = editor.at(with_string + code, "textDocument/signatureHelp")
                check(tip and tip["activeParameter"] == active and "Map<" in tip["signatures"][0]["label"], f"{code}: {tip}")

        for wrapper in end_of_declaration:
            for arguments in ("Map<¦", "Map<¦>", "Map<String, ¦"):
                code = wrapper.replace("@", arguments)
                active = int("String" in arguments)
                map_arguments(code, active)
                if not active:
                    map_arguments(code, active, trigger="<")
        map_arguments("type Last { Option<Map<¦ }", 0)
        for code in ("type Alias = Map<¦", "enum Last { B(Map<¦) }", "void f(Map<¦) {}", "void f() { Map<¦ }"):
            map_arguments(code, 0)
        for code in ("bool f(usize size) => size < ¦;", "bool f(usize size) => size <¦;", "bool f(usize size) => size<¦;"):
            check(items(code, "<") == [], code)
            order(code, ["size"])

        order("void f() { Map<¦; }", ["Satisfies", "u8", "K :="], trigger="<")
        check(items("type Box<¦ T> {}", "<") == [], "generic parameter declaration triggered completion")
        for code in ("void f() { Point p{¦}; }", "void f() { Point p = {¦}; }", "void f() { use({¦}); }",
                     "void f() { Point p{¦", "void f() { Point p = {¦", "void f() { use({¦"):
            for trigger in ("", "{"):
                order(code, ["zebra", "alpha"], trigger=trigger, exact=True)
        for code in ("void f() {¦}", "void f() { if true {¦} }", "type Owner {¦}",
                     "void f(Season s) { match s {¦} }", "import library:{¦};"):
            check(items(code, "{") == [], code)
            check(bool(items(code)), code)

        for code in ("Season f() => ¦;", "void f() { Ranked<¦> value {}; }", "void f() { Season:¦; }",
                     "void f(Season season) { match season {¦} }"):
            found = order(code, ["Spring", "Autumn", "Summer"])
            check([item["label"] for item in found[:3]] == ["Spring", "Autumn", "Summer"], f"{code}: {found}")
        order("void f(Point point) { point.¦; }", ["zebra", "alpha", "access"], exact=True)
        order("void f<usize N>(usize near) { usize nearest = near; count<¦>(); }", ["nearest", "near", "N", "N :=", "Map", "Size"])
        order("void f(u8 first) { u8 second = 1; take(¦); }", ["second", "first", "global", "one", "port :=", "Option", "generic", "nothing"])
        order("void f(u8 first) { u8 second = 1; ¦; }", ["second", "first", "global", "one", "for", "for condition", "bool"])
        order("void f(u8 first) { type LocalType = u8; ¦; }", ["first", "LocalType", "one"])
        for expression in ("¦", "auto value = ¦;"):
            order(f"void f<type T, usize N>(T p, u8 q) {{ u8 near = 1; {expression} }}", ["near", "q", "p", "N", "T"])
        order("type Owner<type Outer, usize M> { void f<type Inner, usize N>(self, Inner p, u8 q)"
              " { u8 near = 1; ¦ } }", ["near", "q", "p", "N", "Inner", "M", "Outer"])
        order("void f<type Zed, type Alpha>(Zed p) { ¦ value = p; }", ["Alpha", "Zed", "Map"])
        order("trait SliceMethod { u8 access(self); } trait SliceMethod in u8[] { u8 access(self) => 1; }"
              " void f(u8[] values) { values.¦; }", ["access", "len", "ptr"], exact=True)
        order("import library:Imported; type Owner<type T> { ¦ }", ["T", "Map", "Imported", "bool", "op", "public"])

        icons = items("void f<usize N>(u8 parameter) { u8 local = 1; u8! mutable = 2; ¦; }")
        kinds = {item["label"]: item["kind"] for item in icons}
        check(all(kinds.get(name) == 6 for name in ("parameter", "local", "mutable", "global")), repr(kinds))
        check(all(kinds.get(name) == 21 for name in ("N", "limit")), repr(kinds))
        for code, name in (("void f() { auto closure = [u8 captured = 1] void() { cap¦; }; }", "captured"),
                           ("void f(u8[2] array) { for auto element in array { ele¦; } }", "element"),
                           ("enum E { Value(u8), Empty } void f(E e) { match e { Value(payload) { pay¦; } else {} } }", "payload")):
            check(items(code)[0]["kind"] == 6, name)
        available = order("void f() { ab¦; }", ["absent"], exact=True)[0]
        check(available.get("labelDetails") == {"description": "library"} and "(library)" in available["detail"], repr(available))

    with server(compiler, root, programs, capabilities=CAPABILITIES) as client:
        _, found = Editor(client, path).completion("void f() { ab¦; }", {"absent"})
        check("labelDetails" not in found["absent"], repr(found))