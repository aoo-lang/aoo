from __future__ import annotations

from pathlib import Path

from test_frontend import check
from lsp_checks.client import Message, server

from .support import point, span, definition, hover_text, hover, MARKDOWN, exact


def type_aliases(compiler: Path, root: Path) -> None:
    library = root / "alias_library.aoo"
    app = root / "alias_app.aoo"
    source = "module alias_library; export type Buffer<type T> = T[2];"
    code = ("import alias_library:Buffer as Imported;\n"
            "i32 main() { type Local<type U> = Imported<U>; "
            "Local<i32> values = [1, 2]; return values[1]; }")
    program: Message = {"name": "aliases", "arguments": [app.name, library.name, "--no-std"]}
    with server(compiler, root, [program]) as client:
        client.open(library, source)
        client.open(app, code)
        check(not client.diagnostics(app), "unsaved imports did not resolve")
        local_use = code.index("Local<i32>")
        local_decl = code.index("Local<type")
        imported_use = code.index("Imported<U>")
        check(definition(client, app.as_uri(), code, local_use) ==
              {"uri": app.as_uri(), "range": span(code, local_decl, "Local")}, "lost local alias declaration")
        check(definition(client, app.as_uri(), code, imported_use) ==
              {"uri": library.as_uri(), "range": span(source, source.index("Buffer"), "Buffer")},
              "lost imported alias declaration")
        hover(client, app.as_uri(), code, local_use, "Local", "type Local<type U> = Imported<U>")
        hover(client, app.as_uri(), code, local_use, "Local", "Local<i32> = i32[2]")
        hover(client, app.as_uri(), code, code.index("values"), "values", "Local<i32> = i32[2]")
        client.edit(library, 2, source.replace("T[2]", "T[3]"))
        check(bool(client.diagnostics(app)), "unsaved alias edit did not change the caller's type")
        client.edit(library, 3, source)
        check(not client.diagnostics(app), "caller did not recover after alias correction")
        hover(client, app.as_uri(), code, code.index("values"), "values", "Local<i32> = i32[2]")


def alias_hover_relationships(compiler: Path, root: Path) -> None:
    library = root / "alias_shapes.aoo"
    app = root / "alias_shapes_app.aoo"
    source = """module shapes;
export type Store<type E, usize N := 1> {
public:
    E value;
    /// Creates a store.
    Store<E, N> make(E x) => {value = x};
    /// Returns the value.
    E get(self) => self.value;
}
/// Also known as Store.
export type Bag = Store;
export type Wrap<type W> = Bag<W>;
export type Again = Wrap;
export type Match<type X> = Tuple<X, X>;
export type Tuple<type A, type B> { public A first; public B second; public B last(self) => self.second; }
export type Bytes<usize N := 2> = u8[N];
void visible(Bag<u8> a) {}
"""
    base = """import shapes:{Bag as Bin, Wrap, Again, Match, Bytes};
type Store {}
type Local<type L> = Wrap<L>;
type Byte = u8;
type Dynamic<usize N> = u8[N + 1];
type More<usize N> = Bytes<N + 1>;
type Larger<usize N> = Bin<u8, N + 1>;
void use<type U>(Bin<U> a, U x, Match<U> pair) {
    Bin<U> b = Bin<U>:make(x);
    Wrap<U> w = Wrap<U>:make(x);
    Local<U> c = Local<U>:make(x);
    Again<
        U
    > d = Again<U>:make(x);
    auto y = b.get();
    auto z = a.get();
    auto last = pair.last();
    Byte sample = 0;
}
void sized<usize N>(u8[N + 1] raw) { Dynamic<N> data = raw; }
void parameter<usize N>(Dynamic<N> input) {}
Dynamic<N> returns<usize N>(u8[N + 1] raw) => raw;
More<N> copy<usize N>(More<N> buffer) => buffer;
void store<usize N>(Larger<N> item) {}
void concrete(i32 x) {
    Bin<i32> b = Bin<i32>:make(x);
    auto value = b.get();
    Bytes<auto> bytes = [1, 2];
}
"""
    one = """void one(Bin<u8> a, Match<u8> pair, Bin<u8, 3> small) {
    use<u8>(a, 0, pair); sized<2>([0; 3]); parameter<2>([0; 3]); returns<2>([0; 3]);
    copy<2>([0; 3]); store<2>(small);
}
"""
    two = """void two(Bin<i32> a, Match<i32> pair, Bin<u8, 4> large) {
    use<i32>(a, 0, pair); sized<3>([0; 4]); parameter<3>([0; 4]); returns<3>([0; 4]);
    copy<3>([0; 4]); store<3>(large);
}
"""
    program: Message = {"name": "alias-hovers", "arguments": [app.name, library.name, "--no-std"]}
    imported = "(alias = shapes:Bag) type Bin = Store"
    docs = "Also known as Store."
    with server(compiler, root, [program], capabilities=MARKDOWN, stdio=True) as client:
        client.open(library, source)
        for version, suffix in enumerate(("", one, two, one + two, two + one, ""), 1):
            code = base + suffix
            applied = (1, 1) if suffix == one else (4, 4) if suffix == two else None
            if version == 1:
                client.open(app, code)
            else:
                client.edit(app, version, code)
            check(not (issues := client.diagnostics(app, version)), repr(issues))
            exact(client, library, source, "type Bag = Store", "Bag",
                  ("export type Bag = Store", "type Store<type E, usize N := 1>"), docs)
            exact(client, library, source, "visible(Bag", "Bag",
                  ("export type Bag = Store", "Bag<u8> = Store<u8, 1usize>"), docs, layout=(1, 1))
            exact(client, app, code, "Bag as Bin", "Bin", (imported, "type shapes:Store<type E, usize N := 1>"), docs)
            exact(client, app, code, "Wrap<L>", "Wrap",
                  ("import type shapes:Wrap<type W> = Bag<W>", "Wrap<L> = shapes:Store<L, 1usize>"), layout=applied)
            for snippet in ("Bin<U> a", "Bin<U> b", "Bin<U>:make"):
                exact(client, app, code, snippet, "Bin", (imported, "Bin<U> = shapes:Store<U, 1usize>"), docs,
                      layout=applied if ":" not in snippet else None)
            exact(client, app, code, "Bin<U> b", "b", ("(local) Bin<U> b", "Bin<U> = shapes:Store<U, 1usize>"))
            exact(client, app, code, "b.get()", "b", ("(local) Bin<U> b", "Bin<U> = shapes:Store<U, 1usize>"))
            for name in ("Bin", "Wrap", "Local", "Again"):
                relation = f"{name}<U> = shapes:Store<U, 1usize>"
                exact(client, app, code, f"{name}<U>:make", "make",
                      ("Store<E, N> Store<E, N>:make(E x)", "E = U\nN = 1\n" + relation), "Creates a store.")
            for name in ("a", "b"):
                exact(client, app, code, f"{name}.get()", "get",
                      ("E Store<E, N>:get(self)", "E = U\nN = 1\nBin<U> = shapes:Store<U, 1usize>"), "Returns the value.")
            exact(client, app, code, "pair.last()", "last",
                  ("B Tuple<A, B>:last(self)", "A = U\nB = U\nMatch<U> = shapes:Tuple<U, U>"))
            exact(client, app, code, "Byte sample", "Byte", "type Byte = u8", layout=(1, 1))
            exact(client, app, code, "Byte sample", "sample", ("(local) Byte sample", "Byte = u8"))
            exact(client, app, code, "Bin<i32>:make", "make",
                  ("Store<E, N> Store<E, N>:make(E x)", "E = i32\nN = 1\nBin<i32> = shapes:Store<i32, 1usize>"), "Creates a store.")
            exact(client, app, code, "Bytes<auto>", "Bytes",
                  ("import type shapes:Bytes<usize N := 2> = u8[N]", "Bytes<auto> = u8[2]"), layout=(2, 1))
            exact(client, app, code, "Again<\n", "Again",
                  ("import type shapes:Again = Wrap", "Again<\n        U\n    > = shapes:Store<U, 1usize>"), layout=applied)
            for snippet, word in (("Dynamic<N> data", "Dynamic"), ("Dynamic<N> input", "Dynamic"),
                                  ("Dynamic<N> input", "input"), ("Dynamic<N> returns", "Dynamic"),
                                  ("More<N> copy", "More"), ("More<N> buffer", "More"), ("More<N> buffer", "buffer"),
                                  ("Larger<N> item", "Larger"), ("Larger<N> item", "item")):
                at = code.index(snippet) + snippet.index(word)
                value = client.request("textDocument/hover", textDocument={"uri": app.as_uri()}, position=point(code, at))
                display = hover_text(value)
                check("<dependent>" not in display, repr(value))
                alias = snippet.split("<")[0]
                for invocation, count, length in ((one, 2, 3), (two, 3, 4)):
                    target = f"shapes:Store<u8, {length}usize>" if alias == "Larger" else f"u8[{length}]"
                    row = f"{alias}<N> = {target} if (N = {count})"
                    check((row in display) == (invocation in suffix), repr((snippet, value)))
            jump = definition(client, app.as_uri(), code, code.index("Bin<U>:make") + len("Bin<U>:"))
            check(jump == {"uri": library.as_uri(), "range": span(source, source.index("make"), "make")}, repr(jump))