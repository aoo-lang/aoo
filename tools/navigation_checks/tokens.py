from __future__ import annotations

from pathlib import Path

from test_frontend import check
from lsp_checks.client import server, units

from .support import Token, point, span, token_map, definition, MARKDOWN, exact


def formatted_delimiters(compiler: Path, root: Path) -> None:
    path = root / "formatted.aoo"
    code = '''void write<u8[auto]... Pieces, type... Ts>(Ts... xs) {}
void show(u8 item) {
    write(f"{{{item}}}");
    write(fr#"{item} {{keep}}"#);
}'''
    with server(compiler, root, stdio=True) as client:
        client.open(path, code)
        check(not (issues := client.diagnostics(path)), repr(issues))
        marked = token_map(client, path.as_uri(), code)
        for offset in (code.index("{item}", code.index('f"')), code.index("{item}", code.index('fr#"'))):
            for at in (offset, offset + len("{item}") - 1):
                pos = point(code, at)
                check(all(line != pos["line"] or not column <= pos["character"] < column + units(item.text)
                          for (line, column), item in marked.items()), repr((pos, marked)))
            pos = point(code, offset + 1)
            check(marked[pos["line"], pos["character"]].text == "item", repr(marked))


def angle_brackets(compiler: Path, root: Path) -> None:
    path = root / "angles.aoo"
    code = """type Box<type T> {}
type Num {
    bool op<<type V>(self, V v) => false;
    i32 op<<<type V>(self, V v) => 0;
}
void accept<type T>() {}
void empty<type... Ts>() {}
void f(Num n, i32 x, i32 y, u8 s, Box<Box<u8>> a) {
    accept<Box<Box<i32>>>();
    accept<
        Box<Box<u8>>
    >();
    empty<>();
    auto c = Num:op<<u8>(n, 1);
    auto d = Num:op<<<u8>(n, 1);
    bool lt = x < y;
    bool gt = x > y;
    auto shl = x << s;
    auto shr = x >> s;
}"""
    with server(compiler, root, stdio=True) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        marked = token_map(client, path.as_uri(), code)

        def brackets(start: int, text: str) -> None:
            for i, word in enumerate(text):
                if word in "<>":
                    pos = point(code, start + i)
                    actual = marked.get((pos["line"], pos["character"]))
                    check(actual == Token(word, "type", False), f"{text} at {pos}: {actual}")
                    highlights = client.request("textDocument/documentHighlight", textDocument={"uri": path.as_uri()}, position=pos)
                    check(highlights == [], repr((text, pos, highlights)))

        for snippet in ("Box<type T>", "accept<type T>", "Box<Box<u8>>", "accept<Box<Box<i32>>>"):
            brackets(code.index(snippet), snippet)
        for snippet in ("<\n        Box<Box<u8>>\n    >", "<>", "<type... Ts>"):
            brackets(code.index(snippet), snippet)
        for name in ("op<", "op<<"):
            for args, decl in (("<type V>", True), ("<u8>", False)):
                start = code.index(name + args)
                pos = point(code, start)
                site = pos["line"], pos["character"]
                check(marked[site] == Token(name, "aooOperator", decl), repr(marked[site]))
                brackets(start + len(name), args)
        for snippet in ("x < y", "x > y", "x << s", "x >> s"):
            pos = point(code, code.index(snippet) + 2)
            check((pos["line"], pos["character"]) not in marked, f"colored operator in {snippet}")
        at = code.index("x < y") + 2
        highlights = client.request("textDocument/documentHighlight", textDocument={"uri": path.as_uri()}, position=point(code, at))
        check(highlights == [{"range": span(code, at, "<"), "kind": 1}], repr(highlights))


def colors(compiler: Path, root: Path) -> None:
    path = root / "colors.aoo"
    code = """u32 limit = 100;
u32! seen = 0;
u64 total<u64 N> = N;
enum Shape { Round(i32), Flat }
type Box {
private:
    u32 count;
    u32![] storage;
    public void push(self!, ~u32 step) { self.count++; self.storage[0] := step; }
public:
    u32 get(self) => self.count;
    u32!* op[]!(self!, usize index) => &self.storage[index]!;
    u32* op[](self, usize index) => &self.storage[index];
    bool op if(self) => true;
    bool op==(self, Box other) => true;
    op u32(~self) => self.count;
}
type Owned { ~self! { self; } }
void poke(u32! m) { m += 1; }
type Byte = u8;
void accept<type U>() {}
void sample<type T>(Box! b, ~u32! x, u32!* p, T![] items, usize..usize r, void*? raw) {
    b.push(x); poke(x!); *p = x; b.get();
    u32 copy = limit; u32! local = copy;
    local = copy; local--; seen += local;
    u8[4] digits = [0, 1, 2, 3];
    for auto! item in items! { item; }
    for u32 i in 0..limit { i; }
    u32 value = copy * x;
    auto c = total<3>;
    bool same = T == u8![] || T == Box!* || T == Byte!;
    accept<(T)!>();
    Box:op[](b, 0); Box:op if(b); Box:op==(b, b);
    ~x;
}
void types(u32~>void seq, [u8]u32(~u32) callback, usize..=usize span) {}
i32 view(Shape s) => match s { Round(v) => v; Flat => 0; };
i32 granted(Shape! s) => match s! { Round(w) => w; Flat => 0; };
i32 move(~Shape s) => match ~s { Round(k) => k; Flat => 0; };
void broken() { u32! still = 1; still++; missing; }"""
    with server(compiler, root) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(any(item["code"] == "type.unknown-name" for item in issues), repr(issues))
        styles: dict[tuple[int, int], set[str]] = {}
        marked = token_map(client, path.as_uri(), code, styles)
        legend = client.capabilities["semanticTokensProvider"]["legend"]
        check(not {"variable", "parameter"}.intersection(legend["tokenTypes"]), repr(legend))

        def mark(snippet: str, word: str, kind: str | None, *modifiers: str) -> None:
            start = code.index(snippet) + snippet.rindex(word)
            pos = point(code, start)
            site = (pos["line"], pos["character"])
            actual = marked.get(site)
            expected = Token(word, kind, "declaration" in modifiers) if kind else None
            check(actual == expected and styles.get(site, set()) == set(modifiers),
                  f"{snippet} ({word}) {actual} {styles.get(site)} != {expected} {modifiers}")

        const, mut = "aooConstant", "aooMutable"
        decl, view, write = "declaration", "aooView", "aooModification"
        for snippet, name, kind, is_view, use in (
            ("limit =", "limit", const, False, "copy = limit"),
            ("seen =", "seen", mut, False, "seen +="),
            ("total<u64", "total", const, False, "total<3>"),
            ("u64 N", "N", const, False, "= N;"),
            ("~u32 step", "step", const, False, ":= step"),
            ("~u32! x", "x", mut, False, "push(x)"),
            ("u32!* p", "p", const, True, "*p = x"),
            ("u32! m", "m", mut, True, "m +="),
            ("T![] items", "items", const, True, "items!"),
            ("copy =", "copy", const, False, "= copy;"),
            ("local =", "local", mut, False, "+= local"),
            ("auto! item", "item", mut, True, "{ item;"),
            ("u32 i ", "i", const, True, "{ i;"),
            ("Round(v)", "v", const, True, "=> v;"),
            ("Round(w)", "w", mut, True, "=> w;"),
            ("Round(k)", "k", const, False, "=> k;"),
        ):
            mods = [view] if is_view else []
            mark(snippet, name, kind, decl, *mods)
            if use in ("seen +=", "*p = x", "m +=", "items!"):
                mods.append(write)
            mark(use, name, kind, *mods)
        mark("private:", "private", "aooVisibility")
        mark("public:", "public", "aooVisibility")
        mark("public void push", "public", "aooVisibility")
        for use in ("push(self!", "~self)", "~self!"):
            mark(use, "self", "aooSelf", decl)
        mark("self.count++", "self", "aooSelf")
        mark("self.count++", "count", "property", write)
        mark("self.storage[0]", "storage", "property", write)
        mark("self.storage[index]!", "index", const, view)
        mark("self.storage[index]!", "storage", "property")
        mark("b.push(x)", "b", mut, view)
        mark("b.push(x)", "push", "method", write)
        mark("b.get()", "get", "method")
        mark("poke(x!)", "x", mut, write)
        mark("T == u8![]", "u8", "type", "defaultLibrary")
        mark("T == Box!*", "Box", "struct")
        mark("T == Byte!", "Byte", "type")
        mark("accept<(T)!>", "T", "typeParameter")
        for snippet in ("T == u8![]", "T == Box!*", "T == Byte!", "accept<(T)!>"):
            mark(snippet, "!", "type")
        for snippet in ("total<u64 N>", "total<3>", "accept<(T)!>"):
            for bracket in "<>":
                mark(snippet, bracket, "type")
        mark(";\n    local = copy;", "local", mut, write)
        mark("local = copy; local--", "local", mut, write)
        mark("local = copy; local--", "copy", const)
        mark("local = copy; local--", "--", None)
        mark("still++", "still", mut, write)
        for name in ("op[]!", "op[]", "op if", "op=="):
            mark(name + "(self", name, "aooOperator", decl)
        for name in ("op[]", "op if", "op=="):
            mark("Box:" + name, name, "aooOperator")
        mark("op u32", "op", "aooOperator", decl)
        mark("op u32", "u32", "type", "defaultLibrary")
        for snippet, symbols in (
            ("u32!* p", "!*"), ("void*? raw", "*?"), ("T![] items", "![]"), ("u8[4]", "[]"),
            ("[u8]u32", "[]"), ("~u32! x", "~!"), ("~self!", "~!"), ("push(self!", "!"),
            ("usize..usize", [".."]), ("usize..=usize", ["..="]), ("u32~>void", ["~>"]),
        ):
            for symbol in symbols:
                mark(snippet, symbol, "type")
        for snippet, symbol in (("copy * x", "*"), ("poke(x!)", "!"), ("~x;", "~"), ("0..limit", ".."),
                                ("storage[0]", "["), ("storage[0]", "]")):
            mark(snippet, symbol, None)


def control_labels(compiler: Path, root: Path) -> None:
    path = root / "control_labels.aoo"
    code = """void jump(bool test, u8 key) {
    'a: for 0..3 {
        if test { continue 'a; }
        break 'a;
    }
    'branch: if test { break 'branch; }
    'cases: match key { 1 { break 'cases; } else {} };
    u8 x = 'pick: if (test) { break 'pick 0; } else 1;
    u8 y = 'choose: match key { 1 { break 'choose x; } else => 2; };
    'unused: for 0..2 {}
}"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        check(not client.diagnostics(path), "valid control labels have diagnostics")
        uri = path.as_uri()
        marked = token_map(client, uri, code)
        for name in ("'a", "'branch", "'cases", "'pick", "'choose", "'unused"):
            sites = []
            for prefix in ("", "continue ", "break "):
                snippet = prefix + name
                if snippet not in code:
                    continue
                at = code.index(snippet) + len(prefix)
                sites.append(at)
                pos = point(code, at)
                check(marked[pos["line"], pos["character"]] == Token(name, "label", at == sites[0]), name)
                exact(client, path, code, snippet, name, "(label) " + name)
                if at != sites[0]:
                    check(definition(client, uri, code, at) == {"uri": uri, "range": span(code, sites[0], name)}, name)
            highlights = client.request("textDocument/documentHighlight", textDocument={"uri": uri}, position=point(code, sites[0]))
            check(highlights == [{"range": span(code, at, name), "kind": 1} for at in sites], repr(highlights))