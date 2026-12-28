from __future__ import annotations

from pathlib import Path

from lsp_checks.client import server
from test_frontend import check

from .support import Token, definition, hover, hover_text, point, span, token_map


def requirement_navigation(compiler: Path, root: Path) -> None:
    path, header = root / "requirements.aoo", root / "lookup.h"
    header.write_text("int ready();\nvoid* address(void);", encoding="utf-8")
    code = """import "C":{ready, address};
trait Into<type T> {}
trait Draw {}
trait Click {}
type User { trait Into<u8> {} }
type Map<type K, type V> {
public:
    K key;
    V value;
    Map<K, V> of(~K key, ~V value) => {key = key, value = value};
}
type NumTo<type V> = Map<u16, V>;
type Both = Map;
enum Res<type T, type E> { Good(T), Bad(E) }
type NumRes<type T> = Res<T, u16>;
trait Describe { u8 describe(self); }
trait Describe in u8(u8) { u8 describe(self) => self(1); }
u8 apply<type F>(F f) if Describe in F => f.describe();
bool generic<type T>() => Into in T;
void run() {
    bool open = Into in User;
    bool part = NumTo in Map<u16, u8>;
    bool traits = Draw in (Draw & Click);
    bool missing = Into in u8;
    bool yes = generic<User>();
    bool no = generic<u8>();
    auto a = NumTo:of(1, 2u8);
    auto b = Both:of(1u16, 2u8);
    auto c = NumTo<u8>:of(1, 2);
    auto d = Res<u8, u16>:Good(1);
    auto e = NumRes:Good(2u8);
    match e { NumRes:Good(v) {} Bad(p) {} };
    auto f = []u8(u8 v) => v;
    auto g = f as u8(u8);
    u8 closure = f.describe();
    u8 function = g.describe();
    i32 alive = ready();
    void* code = address() else return;
    auto callback = code as []i32(~i32);
}
"""
    uri = path.as_uri()
    program = {"name": "requirements", "arguments": [path.name, header.name, "--no-std"]}
    with server(compiler, root, [program]) as client:
        client.open(path, code)
        items = client.diagnostics(path)
        check(not items, repr(items))
        colors = token_map(client, uri, code)

        def offset(snippet: str, word: str) -> int:
            return code.index(snippet) + snippet.index(word)

        def location(at: int, word: str) -> dict:
            return {"uri": uri, "range": span(code, at, word)}

        def description(at: int) -> str:
            result = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
            check(result, f"No hover at {point(code, at)}")
            return hover_text(result)

        def references(at: int) -> list:
            return client.request("textDocument/references", textDocument={"uri": uri}, position=point(code, at),
                                  context={"includeDeclaration": False})

        for snippet, expected in (("Into in User", "true"), ("NumTo in Map<u16, u8>", "true"),
                                  ("Draw in (Draw & Click)", "true"), ("Into in u8", "false")):
            at = code.index(snippet) + snippet.index(" in ") + 1
            text = description(at)
            check(snippet in text and f"= {expected}" in text, text)
        generic = description(code.index("Into in T") + len("Into "))
        check("= true" in generic and "= false" in generic and "User" in generic and "u8" in generic, generic)
        for snippet, name, declared in (("Into in User", "Into", "trait Into"), ("NumTo in Map", "NumTo", "type NumTo")):
            at = offset(snippet, name)
            check(definition(client, uri, code, at) == location(offset(declared, name), name), snippet)
            check(name in description(at), snippet)

        for word, uses, declaration, kind in (
            ("of", ("NumTo:of", "Both:of", "NumTo<u8>:of"), "of(~K", "method"),
            ("Good", ("Res<u8, u16>:Good", "NumRes:Good(2u8)", "NumRes:Good(v)"), "Good(T)", "enumMember"),
        ):
            target = location(offset(declaration, word), word)
            found = references(offset(declaration, word))
            direct = description(offset(uses[0], word))
            for snippet in uses:
                at = offset(snippet, word)
                pos = point(code, at)
                color = colors.get((pos["line"], pos["character"]))
                check(color == Token(word, kind, False), repr((snippet, color)))
                check(definition(client, uri, code, at) == target, snippet)
                check(location(at, word) in found, repr((snippet, found)))
                text = description(at)
                if kind == "enumMember":
                    check(text == direct and word in text, repr((snippet, text, direct)))
                else:
                    check(word in text and "u8" in text and "u16" in text, text)

        declaration = offset("u8 describe(self) =>", "describe")
        shared = references(declaration)
        for snippet, kind in (("closure = f.describe()", "[]u8(u8)"), ("function = g.describe()", "u8(u8)")):
            at = offset(snippet, "describe")
            check(definition(client, uri, code, at) == location(declaration, "describe"), snippet)
            check(location(at, "describe") in shared, repr(shared))
            check(kind in description(at), description(at))

        ready = offset("alive = ready()", "ready")
        ready_text = description(ready)
        check("i32 ready()" in ready_text and "int ready()" in ready_text, ready_text)
        check(definition(client, uri, code, ready) == {"uri": header.as_uri(), "range": span("int ready();", 4, "ready")}, "missing C declaration")
        hover(client, uri, code, offset("code as []i32", "as"), "as", "void* as []i32(~i32)")