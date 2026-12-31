from __future__ import annotations

from pathlib import Path

from test_frontend import ROOT, check
from lsp_checks.client import Message, server

from .inlays import hints
from .instances import HOVER_LIMITS
from .support import (
    Token,
    point,
    span,
    token_map,
    definition,
    hover_text,
    hover,
    MARKDOWN,
    exact,
    hover_sections_text,
)


def pack_colors(compiler: Path, root: Path) -> None:
    path = root / "pack_colors.aoo"
    source = """void collect<u8[auto]... Pieces, type... Ts>(Ts... values) {}
void forward<u8[auto]... Parts, type... Us>(Us... args) {
    collect<...Parts>(...args);
}
type lower = u32;
void kinds<trait... Traits, enum... Enums, usize... Sizes>() {}
void compound(lower*?... pointers, (usize..usize)... ranges, []u8()... callbacks) { ... }
void iterators(u32~>^... sequences) {}
type Pair { public u32 count; }
Pair copy(Pair value) => Pair { ... = value };
trait Join<type... Members> = ...|(Members);
u32 sum(u32... parts) => ...+(parts);
"""
    with server(compiler, root) as client:
        client.open(path, source)
        issues = client.diagnostics(path)
        check([item["code"] for item in issues] == ["parse.hole"], repr(issues))
        marked = token_map(client, path.as_uri(), source)
        for snippet, is_suffix in (
            ("u8[auto]... Pieces", True), ("type... Ts", True), ("Ts... values", True),
            ("u8[auto]... Parts", True), ("type... Us", True), ("Us... args", True),
            ("trait... Traits", True), ("enum... Enums", True), ("usize... Sizes", True),
            ("lower*?... pointers", True), ("(usize..usize)... ranges", True), ("[]u8()... callbacks", True),
            ("u32~>^... sequences", True), ("u32... parts", True), ("type... Members", True),
            ("...Parts>", False), ("...args);", False), ("{ ... }", False), ("{ ... = value }", False),
            ("...+(parts)", False), ("...|(Members)", False),
        ):
            at = source.index(snippet) + snippet.index("...")
            pos = point(source, at)
            actual = marked.get((pos["line"], pos["character"]))
            expected = Token("...", "type", False) if is_suffix else None
            check(actual == expected, f"{snippet}: {actual} != {expected}")


def element_pack_hovers(compiler: Path, root: Path) -> None:
    path = root / "element-pack-hover.aoo"
    source = """\
enum Maybe<type T> { None, Some(T) }
type Entry<type K, type V> { public K key; public V value; }
type Slice<type T> = T[];
usize count<type... Ts>(Maybe<Ts>... values) {
    Maybe<Ts[0]> item0 = dup values[0];
    for auto value in values { match value { None {} Some(item) {} }; }
    return Ts:len;
}
usize slices<type... Ts>(Slice<Ts>... values) => values:len;
usize uniform<type T>(Maybe<T>... values) => values:len;
usize entries<type... Ks, type... Vs>(Entry<Ks, Vs>... pairs) => Ks:len + Vs:len;
"""
    path.write_text(source, encoding="utf8")
    uri = path.as_uri()
    program = {"name": "element pack hovers", "arguments": ["--no-std", path.name]}
    first = ("void first(Maybe<u8> a, Maybe<u16> b, u8[] s, Entry<u8, bool> x, Entry<u16, u32> y) "
             "{ count(a, b); uniform(a, a); slices(s, s); entries(x, y); }\n")
    second = "void second(Maybe<u32> a, Maybe<u32> b) { count(a, b); }\n"
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, calls in enumerate(("", first, first + second), 1):
            code = source + calls
            if version != 1:
                client.edit(path, version, code)
            issues = [d for d in client.diagnostics(path, version) if d["severity"] == 1]
            check(not issues, repr(issues))
            tokens = token_map(client, uri, code)
            for use, declaration, word, kind in (
                ("Maybe<Ts>... values", "enum Maybe", "Maybe", "enum"),
                ("Maybe<Ts>... values", "type... Ts>(Maybe", "Ts", "typeParameter"),
                ("Slice<Ts>... values", "type Slice", "Slice", "type"),
            ):
                start = code.index(use) + use.index(word)
                declared = code.index(declaration) + declaration.index(word)
                pos = point(code, start)
                check(tokens.get((pos["line"], pos["character"])) == Token(word, kind, False), repr(pos))
                target = {"uri": uri, "range": span(code, declared, word)}
                check(definition(client, uri, code, start) == target, repr(target))
                refs = client.request("textDocument/references", textDocument={"uri": uri}, position=pos,
                                      context={"includeDeclaration": True})
                check(target in refs and {"uri": uri, "range": span(code, start, word)} in refs, repr(refs))
            if not calls:
                continue
            for call, name, argument in (
                ("count(a, b);", "count", "Ts = (pack u8, u16)"),
                ("slices(s, s);", "slices", "Ts = (pack u8, u8)"),
                ("uniform(a, a);", "uniform", "values:len = 2"),
            ):
                at = code.index(call)
                answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
                check(answer and answer["range"] == span(code, at, name), repr(answer))
                contents = hover_text(answer)
                check(argument in contents and ("values:len = 2" in contents) == (name == "uniform"), repr(contents))
            hover(client, uri, code, code.index("entries(x, y);"), "entries", "Ks = (pack u8, u16)\nVs = (pack bool, u32)")
            indexed = code.index("values[0]") + len("values")
            hover(client, uri, code, indexed, "[", "values[0] = Maybe<u8>")
            loop = code.index("auto value in") + len("auto ")
            hover(client, uri, code, loop, "value", "Maybe<u8>")
            if version == 3:
                hover(client, uri, code, indexed, "[", "values[0] = Maybe<u32>")
                hover(client, uri, code, loop, "value", "Maybe<u32>")


def separate_pack_parameter_hovers(compiler: Path, root: Path) -> None:
    path = root / "separate-pack-parameter-hovers.aoo"
    source = """\
trait Sink<type... Ts> { usize put(self, Ts... values); }
type Printer {
    trait Sink<u8, u16> { usize put(self, u8 small, u16 large) => (small as usize) + (large as usize); }
    trait Sink<u8, u8> { usize put(self, u8 left, u8 right) => (left as usize) + (right as usize); }
}
type Tee<type... Us> {
    trait Sink<u8, ...Us> { usize put(self, u8 first, Us... rest) => rest:len; }
}
void use(Printer printer, Tee<u16, u32> tee) {
    Sink<u8, u16>:put(printer, values := 1; 2);
    (Sink<u8, u8> in printer).put(values := 1; 2);
    tee.put(1, 2, 3);
}
"""
    path.write_text(source, encoding="utf8")
    uri = path.as_uri()
    program = {"name": "separate pack parameters", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        issues = [item for item in client.diagnostics(path) if item["severity"] == 1]
        check(not issues, repr(issues))
        tokens = token_map(client, uri, source)
        for occurrence, name, written in (("u8 small", "small", "u8"), ("u16 large", "large", "u16")):
            at = source.index(occurrence) + len(written) + 1
            pos = point(source, at)
            check(tokens.get((pos["line"], pos["character"])) == Token(name, "aooConstant", True), repr(pos))
            hover(client, uri, source, at, name, occurrence)
        for call, arguments in (
            (":put(printer", "Ts = (pack u8, u16)"),
            (".put(values", "Ts = (pack u8, u8)"),
            (".put(1, 2, 3)", "Ts = (pack u8, u16, u32)"),
        ):
            at = source.index(call) + 1
            answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(source, at))
            check(answer and answer["range"] == span(source, at, "put"), repr(answer))
            contents = hover_text(answer)
            check("Ts... values" in contents and arguments in contents and "values:len" not in contents, contents)
        at = source.index("rest:len") + len("rest:")
        hover(client, uri, source, at, "len", "rest:len = 2")


def signature_expansion_hovers(compiler: Path, root: Path) -> None:
    path = root / "signature-expansions.aoo"
    source = """\
type Entry<type K, type V> { public K key; public V value; }
type Tuple<type... Ts> [ public Ts... items; ]
type Table<type... Ks, type... Vs> { public Tuple<...Entry<Ks, Vs>> rows; }
Tuple<...Entry<Ks, Vs>> collect<type... Ks, type... Vs>(Tuple<...Entry<Ks, Vs>> sample) => dup sample;
void use(Table<Ks := u8; u16, Vs := bool; u32>* table) {
    auto result = collect<Ks := u8; u16, Vs := bool; u32>(table->rows);
}
"""
    path.write_text(source, encoding="utf8")
    uri = path.as_uri()
    program = {"name": "signature expansion hovers", "arguments": ["--no-std", path.name]}
    instantiation = "Tuple<Entry<u8, bool>, Entry<u16, u32>>"
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        issues = [d for d in client.diagnostics(path) if d["severity"] == 1]
        check(not issues, repr(issues))
        hover(client, uri, source, source.index("rows;"), "rows", "Tuple<...Entry<Ks, Vs>>")
        call = source.index("collect<Ks :=")
        hover(client, uri, source, call, "collect", "Ks = (pack u8, u16)\nVs = (pack bool, u32)")
        field = source.index("->rows") + 2
        hover(client, uri, source, field, "rows", "Tuple<...Entry<Ks, Vs>>")
        hover(client, uri, source, field, "rows", "Ks = u8, u16\nVs = bool, u32")
        hover(client, uri, source, source.index("result ="), "result", instantiation)


def forwarded_pack_hovers(compiler: Path, root: Path) -> None:
    path = root / "forwarded-pack-hovers.aoo"
    source = """\
type Tuple<type... Items> [ public Items... values; ]
type Hold<type... Ks> {
    public Hold<...Ks>* me(self) => &self;
    public Tuple<...Ks*>* map(self, Tuple<...Ks*>* value) => value;
}
type Cell<type U> { public Cell<U>* me(self) => &self; }
Hold<...Us>* deduce<type... Us>(Hold<...Us>* value) => value;
void inspect<type T, type... Ts>(Hold<...Ts>* hold, Hold<bool, ...Ts>* padded, Tuple<...Ts*>* tuple, Cell<T>* cell) {
    auto plain = hold;
    auto method = hold->me();
    auto mapped = hold->map(tuple);
    auto mixed = padded->me();
    auto inferred = deduce(hold);
    auto cellPlain = cell;
    auto cellMethod = cell->me();
}
"""
    path.write_text(source, encoding="utf8")
    uri = path.as_uri()
    program = {"name": "forwarded pack hovers", "arguments": ["--no-std", path.name]}
    call1 = "void first(Hold<u8>* a, Hold<bool, u8>* b, Tuple<u8*>* c, Cell<u8>* d) { inspect(a, b, c, d); }\n"
    call2 = "void second(Hold<u16, u32>* a, Hold<bool, u16, u32>* b, Tuple<u16*, u32*>* c, Cell<u16>* d) { inspect(a, b, c, d); }\n"
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, calls in enumerate(("", call1, call1 + call2), 1):
            code = source + calls
            if version != 1:
                client.edit(path, version, code)
            issues = [d for d in client.diagnostics(path, version) if d["severity"] == 1]
            check(not issues, repr(issues))
            for word, expected in (
                ("plain", "Hold<...Ts>*"), ("method", "Hold<...Ts>*"), ("mapped", "Tuple<...Ts*>*"),
                ("cellPlain", "Cell<T>*"), ("cellMethod", "Cell<T>*"),
            ):
                hover(client, uri, code, code.index(f"{word} ="), word, f"auto = {expected}")
            for word, first, second in (
                ("mixed", "Hold<bool, u8>*", "Hold<bool, u16, u32>*"),
                ("inferred", "Hold<u8>*", "Hold<u16, u32>*"),
            ):
                offset = code.index(f"{word} =")
                answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
                contents = hover_text(answer)
                check("...Ks" not in contents and "...Us" not in contents, repr(contents))
                if version == 1:
                    check("auto = " not in contents, repr(contents))
                else:
                    check(first in contents, repr(contents))
                    if version == 3:
                        check(second in contents, repr(contents))


def pack_hovers(compiler: Path, root: Path) -> None:
    path = root / "pack_hovers.aoo"
    source = '''void collect<u8[auto]... Pieces, type... Ts>(Ts... values) {}
void forward<type... Ts>(Ts... values) {
    if Ts:len > 0 { auto first = dup values[0]; }
    collect(...values);
}
trait Shape { void measure(self); }
type Point { trait Shape { void measure(self) {} } }
bool implemented<type T>() => Shape in T;
void use(u32 value) {
    collect(f"x={value}");
    forward(value, true);
    collect();
    implemented<Point>();
}'''
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, source)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        uri = path.as_uri()
        for snippet, word, expected in (
            ('collect(f"x=', "collect", 'Pieces = (pack "x=", "")'),
            ("forward(value", "forward", "Ts = (pack u32, bool)"),
            ("collect();", "collect", "Ts = (pack)"),
            ("Ts:len", "len", "Ts:len = 2"),
            ("values[0]", "[", "values[0] = u32"),
            ("...values);", "...", "Ts... values"),
            ("Shape in T", "in", "Shape in T = true if (T = Point)"),
        ):
            hover(client, uri, source, source.index(snippet) + snippet.index(word), word, expected)
        at = source.index("{value}") + 1
        check(definition(client, uri, source, at) == {"uri": uri, "range": span(source, source.index("u32 value") + 4, "value")},
              "interpolation lost its enclosing binding")
        client.edit(path, 2, source.replace("{value}", "{missing}"))
        check(bool(client.diagnostics(path, 2)), "editing an interpolation did not invalidate its analysis")
        client.edit(path, 3, source)
        check(not client.diagnostics(path, 3), "correcting an interpolation left stale errors")
        source += '''
u8 bump(u8! byte) { byte += 1; return byte; }
void update(u8! value) {
    collect(f"{bump(value!)} {if true { u32 widened = value; break widened; } else 0u32}");
}'''
        client.edit(path, 4, source)
        issues = client.diagnostics(path, 4)
        check(len(issues) == 1 and issues[0]["code"] == "flow.unreachable" and issues[0]["severity"] == 2
              and issues[0]["range"] == span(source, source.rindex("0u32"), "0u32"), repr(issues))
        styles: dict[tuple[int, int], set[str]] = {}
        marked = token_map(client, uri, source, styles)
        pos = point(source, source.index("value!)}"))
        key = pos["line"], pos["character"]
        check(marked[key].text == "value" and "aooModification" in styles[key], "lost the mutable grant inside interpolation")
        at = source.index("value; break widened") + len("value")
        check({"position": point(source, at), "label": " as u32"} in hints(client, path, source), "lost the conversion hint inside interpolation")


def expansion_labels(compiler: Path, root: Path) -> None:
    path = root / "expansion_labels.aoo"
    source = """void sink(u8... values) {}
u8 row(u8... values) => values:len as u8;
u8 add(u8 a, u8 b) => a + b;
void forward(u8... xs) {
    sink(...'outer(row(...'inner(add(xs'outer, xs'inner)))), ...'outer(xs'outer));
    sink(...'unused(xs));
}
void exercise() { forward(1, 2); }
void types<type... Ts>() {}
void typeArgs<type... Ts>() => types<...'typesLabel(Ts'typesLabel)>();
trait Choice<type... Ts> = ...|'traitLabel(Ts'traitLabel);
u8 sum(u8... xs) => ...+'foldLabel(xs'foldLabel);"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, source)
        check(not client.diagnostics(path), "valid nested expansion has diagnostics")
        uri = path.as_uri()
        exact(client, path, source, "'unused(", "'unused", "(label) 'unused")
        for name in ("'typesLabel", "'traitLabel", "'foldLabel"):
            begin = source.rindex(name)
            end = source.index(name)
            exact(client, path, source, name + "(", name, "(label) " + name)
            exact(client, path, source, name + ")", name, "(label) " + name)
            check(definition(client, uri, source, begin + 1) == {"uri": uri, "range": span(source, end, name)},
                  f"wrong expansion declaration for {name}")
        for version, code in enumerate((source, source.replace("'inner", "'renamed")), 1):
            if version > 1:
                client.edit(path, version, code)
                check(not client.diagnostics(path, version), "renaming left stale expansion bindings")
            inner = "'inner" if version == 1 else "'renamed"
            exact(client, path, code, inner + "(", inner, "(label) " + inner)
            exact(client, path, code, "xs" + inner, inner, "(label) " + inner)
            first_outer = code.index("'outer(")
            first_use = code.index("xs'outer") + 2
            for start, destination, name in (
                (first_use, first_outer, "'outer"),
                (code.index("xs" + inner) + 2, code.index(inner + "("), inner),
                (code.rindex("xs'outer") + 2, code.rindex("'outer("), "'outer"),
            ):
                check(definition(client, uri, code, start + 1) == {"uri": uri, "range": span(code, destination, name)},
                      f"wrong expansion boundary for {name}")
            check(definition(client, uri, code, first_use - 2) ==
                  {"uri": uri, "range": span(code, code.index("... xs") + 4, "xs")}, "pack name lost its declaration")
            references = client.request("textDocument/documentHighlight", textDocument={"uri": uri},
                                        position=point(code, first_outer))
            check(references == [{"range": span(code, offset, "'outer"), "kind": 1}
                                 for offset in (first_outer, first_use)], f"wrong expansion label highlights: {references!r}")
        client.edit(path, 3, source.replace("xs'inner)))", "xs'inner))"))
        check(bool(client.diagnostics(path, 3)), "missing inner delimiter produced no diagnostics")
        client.edit(path, 4, source)
        check(not client.diagnostics(path, 4), "nested delimiter recovery left stale diagnostics")


def standard_forwarded_packs(compiler: Path, root: Path) -> None:
    output, sink, app = ROOT / "std/io/print.aoo", ROOT / "std/io/byte_sink.aoo", root / "pack_app.aoo"
    code, trait = output.read_bytes().decode(), sink.read_bytes().decode()
    base = "import std:io:{print, println, eprint, eprintln};\n"
    one = 'print(f"Hello, World!\\n"); println(f"line"); eprint(f"error"); eprintln(f"error line");'
    two = 'print(f"value {1u8}"); println(f"value {1u8}"); eprint(f"value {1u8}"); eprintln(f"value {1u8}");'
    program: Message = {"name": "app", "arguments": [app.name, str(ROOT / "std")]}
    signature = ("void ByteSink:appendFormat<u8[auto]... Pieces, Printable... Ts>(self!, Ts... args) "
                 "if Pieces:len == 0 || Pieces:len == Ts:len + 1")
    docs = (
        "Writes argument displays in order with no implicit separator.\n\n"
        "A formatted string interleaves its literal pieces with the argument displays.\n"
        "\n"
        "```aoo\n"
        "import std:text:String;\n"
        "String! text = String:new(\"count=\");\n"
        "text.appendFormat(f\"{2u8}/{3u8}\");\n"
        "if (text != \"count=2/3\") return 1;\n"
        "```"
    )
    with server(compiler, root, [program], capabilities=MARKDOWN, stdio=True) as client:
        client.open(output, code)
        for version, calls in enumerate(("", one, one + two, ""), 1):
            source = base + f"void use() {{ {calls} }}"
            if version == 1:
                client.open(app, source)
            else:
                client.edit(app, version, source)
            check(not (issues := client.diagnostics(app, version)), repr(issues))
            styles: dict[tuple[int, int], set[str]] = {}
            token_map(client, output.as_uri(), code, styles)
            for name in ("print", "println", "eprint", "eprintln"):
                start = code.index(f"export void {name}<")
                for member in (("appendFormat", "append") if name.endswith("ln") else ("appendFormat",)):
                    at = code.index(f"out.{member}{'<' if member == 'appendFormat' else '('}", start) + len("out.")
                    pos = point(code, at)
                    check("aooModification" in styles[pos["line"], pos["character"]], f"Missing mutable receiver for {name}.{member}")
                    target, target_code = (sink, trait) if member == "appendFormat" else (output, code)
                    site = target_code.index("void " + member) + len("void ")
                    check(definition(client, output.as_uri(), code, at) == {"uri": target.as_uri(), "range": span(target_code, site, member)},
                          f"Wrong definition for {name}.{member}")
                    answer = client.request("textDocument/hover", textDocument={"uri": output.as_uri()}, position=pos)
                    if member == "appendFormat":
                        check(answer and hover_text(answer) == f"```aoo\n{signature}\n```\n\n{docs}", repr(answer))
                    else:
                        check(answer and "void Stream:append(self!, u8[] bytes)" in hover_text(answer), repr(answer))
                for pack, declaration in (("Pieces", "u8[auto]... Pieces"), ("args", "Ts... args")):
                    at = code.index("..." + pack, code.index("out.appendFormat", start))
                    hover(client, output.as_uri(), code, at, "...", declaration)
            if calls:
                hover(client, app.as_uri(), source, source.index('print(f"Hello'), "print", 'Pieces = (pack "Hello, World!\\n")')


def computed_packs(compiler: Path, root: Path) -> None:
    path = root / "computed_packs.aoo"
    base = """void collect<usize... V>() {}
void collectTypes<type First, type... Rest>() {}
void sink<type... Ts>(Ts... args) {}
void inner<bool Run, usize... Ns>() {
    if (Run) collect<...(Ns + 1)>();
}
void innerTypes<bool Run, type... Ts>() {
    if (Run) collectTypes<bool, ...Ts*>();
}
void outer<bool Run, type... Ts>(Ts... inputs) {
    if (Run) sink(...(inputs + 1));
    auto types = Ts:len;
    auto count = inputs:len;
    if (inputs:len != 0) { auto first = inputs[0]; }
}
void offset<type T>(T x) { auto next = x + 1; }
"""
    nonempty = "void one() { inner<true, 1, 2>(); innerTypes<true, u8, u16>(); outer<true>(2u8, 3u16); offset<u16>(4); }\n"
    empty = "void two() { inner<true>(); innerTypes<true>(); outer<true>(); offset<u8>(4); }\n"
    inactive = "void three() { inner<false>(); innerTypes<false>(); outer<false>(); }\n"
    uri = path.as_uri()
    edits = ("", nonempty, empty, empty + inactive + nonempty, nonempty + inactive + empty, "")
    with server(compiler, root, stdio=True) as client:
        for version, extra in enumerate(edits, 1):
            code = base + extra
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            check(not [issue for issue in client.diagnostics(path, version) if issue["severity"] == 1], code)
            for site, value in (("...(Ns", "(pack 2, 3)"), ("...Ts*", "(pack u8*, u16*)"), ("...(inputs", "(pack u8, u16)")):
                at = code.index(site)
                answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
                if not extra:
                    check(answer is None, repr(answer))
                    continue
                check(answer and answer["range"] == span(code, at, "..."), repr(answer))
                display = hover_sections_text(answer)
                check((value in display) == (nonempty in extra), display)
                check(("= (pack) if (Run = true" in display) == (empty in extra), display)
                check("Run = false" not in display, display)
            for site in ("Ts:len", "inputs:len", "inputs[0]"):
                word = "len" if ":" in site else "["
                at = code.index(site) + site.index(word)
                answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
                if word == "[" and nonempty in extra:
                    assert answer
                    check(hover_sections_text(answer).startswith("inputs[0] = u8 if ("), repr(answer))
                elif word == "len":
                    assert answer
                    display = hover_sections_text(answer)
                    shown, _, docs = display.rpartition("\n\n")
                    signature, *cases = shown.splitlines()
                    check(signature == f"usize {site}" and docs == "The number of elements in the pack.", display)
                    check((f"{site} = 2 if (" in shown) == (nonempty in extra), display)
                    check((f"{site} = 0 if (" in shown) == (empty in extra or inactive in extra), display)
                    check(all(" if (" in line for line in cases), display)
                    check(all("inputs:len" not in line.partition(" if (")[2] for line in cases), display)
                else:
                    check(answer is None, repr(answer))
            if extra:
                for word in ("+", "1"):
                    answer = client.request("textDocument/hover", textDocument={"uri": uri},
                                            position=point(code, code.index("x + 1") + "x + 1".index(word)))
                    assert answer
                    display = hover_sections_text(answer)
                    check(("if (T = u16)" in display) == (nonempty in extra)
                          and ("if (T = u8)" in display) == (empty in extra), display)

        counts = (HOVER_LIMITS["pack"] + 1, HOVER_LIMITS["pack"] + 2)
        large = ["outer<true>(" + ", ".join("1u8" for _ in range(count)) + ");" for count in counts]
        code = base + "void big() { outer<true>(1u8, 2u8); " + " ".join(large) + " }\n"
        version = len(edits) + 1
        client.edit(path, version, code)
        check(not [issue for issue in client.diagnostics(path, version) if issue["severity"] == 1], code)
        at = code.index("inputs:len") + len("inputs:")
        answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
        assert answer
        display = hover_sections_text(answer)
        for count in counts:
            check(any(line.startswith(f"inputs:len = {count} if (") and f", inputs:len = {count})" in line
                      for line in display.splitlines()), display)
        at = code.index("outer<true>(1u8, 2u8)")
        hover(client, uri, code, at, "outer", "inputs:len = 2")