from __future__ import annotations

from pathlib import Path

from test_frontend import check
from test_grouped_calls import CALLS as GROUPED_CALLS
from lsp_checks.client import Message, server

from .support import Token, point, span, token_map, definition, hover_text, hover, MARKDOWN, exact


def grouped_call_hovers(compiler: Path, root: Path) -> None:
    path = root / "grouped_calls.aoo"
    uri = path.as_uri()
    code = GROUPED_CALLS
    program: Message = {"name": "grouped-call-hovers", "arguments": [path.name, "--no-std"]}
    with server(compiler, root, [program], capabilities=MARKDOWN, stdio=True) as client:
        client.open(path, code)
        check(not (issues := client.diagnostics(path)), repr(issues))
        marked = token_map(client, uri, code)
        for snippet, name, detail, declared, kind in (
            ("(ident<i32>)(3)", "ident", "T = i32", "ident<type T>", "function"),
            ("(max)(a, b)", "max", "T = i32", "max<type T>", "function"),
            ("((obj.id<i32>))(3)", "id", "T = i32", "id<type T>", "method"),
            ("(X:id<i32>)(obj, 3)", "id", "T = i32", "id<type T>", "method"),
            ("((p->id))(input)", "id", "T = i32", "id<type T>", "method"),
            ("((count))(a, b, true)", "count", "Ts = (pack i32, i32, bool)", "count<type... Ts>", "function"),
            ("(count)()", "count", "args:len = 0", "count<type... Ts>", "function"),
            ("bias := bias", "bias", "(parameter) i32 bias := 2", "bias := 2", "aooConstant"),
        ):
            at = code.index(snippet) + snippet.index(name)
            hover(client, uri, code, at, name, detail)
            jump = definition(client, uri, code, at)
            check(jump == {"uri": uri, "range": span(code, code.index(declared), name)}, repr((snippet, jump)))
            pos = point(code, at)
            check(marked.get((pos["line"], pos["character"])) == Token(name, kind, False), snippet)


def instantiations(compiler: Path, root: Path) -> None:
    path = root / "instances.aoo"
    source = ("T first<type T>(T a) { auto x = a; auto sum = a + a; auto same = 1i32; return x; }\n"
              "T pick<type T, u64 N>(T a) => a;\n"
              "i32 use() => pick<i32, 7>(1);\n"
              "u64 amount<u64 N> = N;\n"
              "u64 pair = amount<5> + amount<5>;\n")
    types = ("i32", "i64", "u8", "u16", "u32", "u64", "i16")
    with server(compiler, root, capabilities=MARKDOWN) as client:
        for version, count in enumerate((0, 1, 7, 0), 1):
            code = source + "".join(f"{t} fn{i}() => first(1{t});\n" for i, t in enumerate(types[:count]))
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            exact(client, path, code, "pick<i32", "pick", ("T pick<type T, u64 N>(T a)", "T = i32\nN = 7"))
            exact(client, path, code, "amount<5>", "amount", ("(comptime) u64 amount<u64 N>", "N = 5"))
            exact(client, path, code, "amount<5>;", "amount", ("(comptime) u64 amount<u64 N>", "N = 5"))
            if count:
                exact(client, path, code, "first(1i32", "first", ("T first<type T>(T a)", "T = i32"))
                exact(client, path, code, "same =", "same", ("(local) auto same", "auto = i32"))
                sums = "\n".join(f"auto = {t} if (T = {t})" for t in sorted(types[:count])[:5])
                if count > 5:
                    sums += f"\n... and {count - 5} more"
                exact(client, path, code, "auto sum", "auto", sums)
            exact(client, path, code, "auto x", "auto", "auto = T")
            for snippet in ("x = a", "return x"):
                exact(client, path, code, snippet, "x", ("(local) auto x", "auto = T"))

        code = ("T gen<type T, u64 N := 2>(T a) { auto v = a; return v; }\n"
                "i32 x() => gen(1i32);\nu8 y() => gen(1u8);")
        client.edit(path, 5, code)
        issues = client.diagnostics(path, 5)
        check(not issues, repr(issues))
        for snippet in ("T a", "v = a"):
            exact(client, path, code, snippet, "a", "(view) T a")
        exact(client, path, code, "auto v", "auto", "auto = T")
        exact(client, path, code, "gen(1i32", "gen", ("T gen<type T, u64 N := 2>(T a)", "T = i32\nN = 2"))
        invalid = code.replace("N := 2", "N = 2")
        client.edit(path, 6, invalid)
        issues = client.diagnostics(path, 6)
        check([d["code"] for d in issues] == ["parse.default-marker"], repr(issues))
        exact(client, path, invalid, "T a", "a", "(view) T a")
        code = code.replace("gen(1u8)", "gen<u8, 3>(1u8)")
        client.edit(path, 7, code)
        issues = client.diagnostics(path, 7)
        check(not issues, repr(issues))
        exact(client, path, code, "T a", "a", "(view) T a")


def generic_contexts(compiler: Path, root: Path) -> None:
    path = root / "box.aoo"
    code = """type Box<type T> {
    public T![] data;
    public usize n;
    public void other(self) {}
    public void fill(self, T value) {
        T local = value;
        self.other();
        auto d = self.data;
        auto k = self.n;
        auto length = self.data.len();
        void* address = self.data.ptr() as void*;
        T num = 5;
        auto q = local as u64;
        auto sum = value + value;
        auto flag = value == value;
        auto r = value..value;
    }
}
type Wrap<type K> {
    public Box<K> b;
    public void visit(self) {
        auto view = self.b.data;
        self.b.other();
    }
}
void same<type T>(Box<T*> p, Box<T> t) {
    auto a = p.data;
    p.other();
    auto b = t.data;
    t.other();
}
type Sized<type U, usize N> {
    public U[N] values;
    public void inspect(self) { auto arr = self.values; auto part = self.values[..]; }
}
void consume<type E, usize Count>(Sized<E, Count> s) {
    auto arr = s.values;
    s.inspect();
}
void call<type V>(V x) { accept(x); }
void accept<type A>(A arg) {}
"""
    calls = ("""void run(Box<u8> b, Wrap<u8> w, Box<u8*> p, Sized<u8, 2> s) {
    auto data = b.data;
    b.fill(1);
    w.visit();
    same<u8>(p, b);
    consume<u8, 2>(s);
    call<u8>(2);
}
""", """void second(Box<u32> b, Wrap<u32> w, Box<u32*> p, Sized<u32, 2> s) {
    auto data = b.data;
    b.fill(1);
    w.visit();
    same<u32>(p, b);
    consume<u32, 2>(s);
    call<u32>(2);
}
""")
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        for version in (1, 2, 3):
            if version > 1:
                code += calls[version - 2]
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for snippet, word, declaration in (
                ("self.data", "data", "(field) T![] Box<T>:data"),
                ("T value", "value", "(view) T value"), ("local = value", "value", "(view) T value"),
                ("local = value", "local", "(local) T local"), ("self.other()", "other", "void Box<T>:other(self)"),
                ("auto d =", "auto", "auto = T![]"), ("d = self.data", "d", ("(local) auto d", "auto = T![]")),
                ("k = self.n", "k", ("(local) auto k", "auto = usize")),
                ("self.b.data", "data", ("(field) T![] Box<T>:data", "T = K")),
                ("self.b.other", "other", ("void Box<T>:other(self)", "T = K")),
                ("view = self.b", "view", ("(local) auto view", "auto = K![]")),
                ("p.data", "data", ("(field) T![] Box<T>:data", "T = T*")),
                ("p.other", "other", ("void Box<T>:other(self)", "T = T*")),
                ("t.data", "data", "(field) T![] Box<T>:data"),
                ("t.other", "other", "void Box<T>:other(self)"),
                ("self.values;", "values", "(field) U[N] Sized<U, N>:values"),
                ("arr = self.values", "arr", ("(local) auto arr", "auto = U[N]")),
                ("s.values;", "values", ("(field) U[N] Sized<U, N>:values", "U = E\nN = Count")),
                ("s.inspect", "inspect", ("void Sized<U, N>:inspect(self)", "U = E\nN = Count")),
                ("arr = s.values", "arr", ("(local) auto arr", "auto = E[Count]")),
                ("usize Count", "Count", "(comptime) usize Count"),
                ("accept(x)", "accept", ("void accept<type A>(A arg)", "A = V")),
            ):
                exact(client, path, code, snippet, word, declaration)
            exact(client, path, code, "self.data.len()", "len", "usize T![]:len(self)", "Built-in method.")
            exact(client, path, code, "ptr() as void*", "as", "T!*:op void*(~self)", "Built-in operator.", expression="T!* as void*")
            exact(client, path, code, "num = 5", "5", "(literal) T = 5", "Type inferred from context.")
            exact(client, path, code, "value..value", "..", "T..T", "Includes start, excludes end.")
            exact(client, path, code, "self.values[..]", "..", "usize..usize",
                  "Includes start, excludes end.\n\nstart = 0\n\nend = N")
            if version > 1:
                exact(client, path, code, "data = b.data", "b", "(view) Box<u8> b")
                exact(client, path, code, "b.data;\n    b.fill", "data", ("(field) T![] Box<T>:data", "T = u8"))
                exact(client, path, code, "b.fill(1)", "fill", ("void Box<T>:fill(self, T value)", "T = u8"))
                sums = ("auto = u32 if (T = u32)\n" if version == 3 else "") + "auto = u8 if (T = u8)"
                exact(client, path, code, "auto sum", "auto", sums)
            if version == 3:
                exact(client, path, code, "auto flag", "auto", "auto = bool")


def dependent_members(compiler: Path, root: Path) -> None:
    path = root / "dependent.aoo"
    code = """type One { public u8![] data; }
type Two { public u8![] data; }
type Three { public u16![] data; }
void inspect<type T>(T input) {
    auto d = input.data;
}
"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        for version, (name, results) in enumerate((
            ("", ""),
            ("One", "auto = u8![] if (T = One)"),
            ("Two", "auto = u8![] if (T = One)\nauto = u8![] if (T = Two)"),
            ("Three", "auto = u8![] if (T = One)\nauto = u16![] if (T = Three)\nauto = u8![] if (T = Two)"),
        ), 1):
            if name:
                code += f"void run{version}({name} a) {{ inspect<{name}>(a); }}\n"
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            exact(client, path, code, "d = input.data", "d", ("(local) auto d", results))


def generic_subscripts(compiler: Path, root: Path) -> None:
    path = root / "generic_subscripts.aoo"
    uri = path.as_uri()
    base = """type Buf<type Elem> {
    Elem!* data;
public:
    Buf<Elem> make(Elem!* data) => {data = data};
    usize op..(self) => 2;
    /// Reads an element.
    Elem* op[](self, usize index) => &self.data[index];
    /// Borrows a mutable element.
    Elem!* op[]!(self!, usize index) => &self.data[index]!;
    /// Reads part of the buffer.
    Elem[] op[..](self, usize..usize range) => self.data[range];
    /// Borrows a mutable slice.
    Elem![] op[..]!(self!, usize..usize range) => self.data[range];
    void take(self, Elem[] items) {}
    void clear(self!) {}
    void check(self!, usize..usize range) {
        auto read = &self[0];
        auto write = &self[1]!;
        Elem[] view = self[range];
        Elem![] edit = self[0..2];
        self.take(self[..]);
    }
}
void reuse<type Elem>(Elem!* data) {
    auto! tmp = Buf<Elem>:make(data);
    tmp.take(tmp[..]);
    tmp.clear();
}
void rename<type U>(U!* data) {
    auto! tmp = Buf<U>:make(data);
    auto! forwarded = tmp;
    forwarded.take(forwarded[..]);
    forwarded.clear();
}
void choose<type K>(Buf<u8> x, K key) { auto picked = x[key]; }
void expected<type K>(Buf<u8>! x) { K part = x[..]; }
type Read { u8 n; public void act(self) {} }
type Write { u8 n; public void act(self!) {} }
type Item<type U> { public u8! n = 0; public void change(self!) {} }
void project<type U>(Buf<U>! b) { b[0].act(); }
void knownProjection<type U>(Buf<Write>! b) { b[1].act(); }
void fields<type U>(Buf<Item<U>>! items) {
    auto n = items[2].n;
    items[3].n = 1;
    items[4].change();
}
void arrays(u8[2] data, usize..usize r) {
    auto value = data[0];
    auto view = data[r];
    auto nested = data[0..2][0];
    bool equal = u8[2] == u8[2];
}
"""
    invocations = (
        """void first(u8!* data, Buf<Read>! read) {
    Buf<u8>! b = Buf<u8>:make(data);
    b.check(0..1); reuse(data); rename(data);
    choose<usize>(b, 0); expected<u8[]>(b!);
    project<Read>(read!);
}""",
        """void second(u16!* data, Buf<u8>! b, Buf<Write>! write) {
    Buf<u16>! wide = Buf<u16>:make(data);
    wide.check(0..1); reuse(data); rename(data);
    choose<usize..usize>(b, 0..1); expected<u8![]>(b!);
    project<Write>(write!); knownProjection<u16>(write!);
}""",
    )
    checks = (
        ("&self[0]", "Elem* Buf<Elem>:op[](self, usize index)", "Reads an element.", "op[](self"),
        ("&self[1]!", "Elem!* Buf<Elem>:op[]!(self!, usize index)", "Borrows a mutable element.", "op[]!(self!"),
        ("self[range];\n        Elem![] edit", "Elem[] Buf<Elem>:op[..](self, usize..usize range)", "Reads part of the buffer.", "op[..](self"),
        ("self[0..2]", "Elem![] Buf<Elem>:op[..]!(self!, usize..usize range)", "Borrows a mutable slice.", "op[..]!(self!"),
        ("self.take(self[..])", "Elem[] Buf<Elem>:op[..](self, usize..usize range)", "Reads part of the buffer.", "op[..](self"),
    )
    call = "void Buf<Elem>:take(self, Elem[] items)"

    def target(code: str, name: str) -> Message:
        return {"uri": uri, "range": span(code, code.index(name), name.split("(")[0])}

    with server(compiler, root, capabilities=MARKDOWN, stdio=True) as client:
        for version, active in enumerate(((), (0,), (0, 1), (1,), ()), 1):
            code = base + "\n".join(invocations[i] for i in active)
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            check(not (issues := client.diagnostics(path, version=version)), repr(issues))
            document = {"uri": uri}
            marked = token_map(client, uri, code)
            for snippet, signature, docs, name in checks:
                exact(client, path, code, snippet, "[", signature, docs)
                start = code.index(snippet)
                declared = target(code, name)
                pos = point(code, start + snippet.index("["))
                check(marked[pos["line"], pos["character"]] == Token("[", "operator", False), snippet)
                for word in "[]":
                    at = start + snippet.index(word)
                    jump = definition(client, uri, code, at)
                    check(jump == declared, repr((snippet, word, jump)))
                    check(client.request("textDocument/documentHighlight", textDocument=document, position=point(code, at)) == [], snippet)
            exact(client, path, code, "tmp.take(tmp", "take", call)
            exact(client, path, code, "forwarded.take(forwarded", "take", (call, "Elem = U"))
            exact(client, path, code, "tmp.clear()", "clear", "void Buf<Elem>:clear(self!)")
            exact(client, path, code, "forwarded.clear()", "clear", ("void Buf<Elem>:clear(self!)", "Elem = U"))
            exact(client, path, code, "b[1].act()", "[", ("Elem!* Buf<Elem>:op[]!(self!, usize index)", "Elem = Write"),
                  "Borrows a mutable element.")
            for snippet, signature, docs, name in (
                ("items[2].n", "Elem* Buf<Elem>:op[](self, usize index)", "Reads an element.", "op[](self"),
                ("items[3].n", "Elem!* Buf<Elem>:op[]!(self!, usize index)", "Borrows a mutable element.", "op[]!(self!"),
                ("items[4].change()", "Elem!* Buf<Elem>:op[]!(self!, usize index)", "Borrows a mutable element.", "op[]!(self!"),
            ):
                exact(client, path, code, snippet, "[", (signature, "Elem = Item<U>"), docs)
                at = code.index(snippet) + snippet.index("[")
                check(definition(client, uri, code, at) == target(code, name), snippet)
            for snippet, operators, conditions in (
                ("x[key]", ("op[](self", "op[..](self"), ("K = usize", "K = usize..usize")),
                ("K part = x[..]", ("op[..](self", "op[..]!(self!"), ("K = u8[]", "K = u8![]")),
                ("b[0].act()", ("op[](self", "op[]!(self!"), ("U = Read", "U = Write")),
            ):
                at = code.index(snippet) + snippet.index("[")
                answer = client.request("textDocument/hover", textDocument=document, position=point(code, at))
                if not active:
                    check(answer is None, repr(answer))
                    continue
                check(answer is not None, snippet)
                display = hover_text(answer)
                for i in range(2):
                    check((f"if ({conditions[i]})" in display) == (i in active), display)
                links = [target(code, operators[i]) for i in active]
                for where in (at, code.index(snippet) + snippet.index("]")):
                    actual = definition(client, uri, code, where)
                    check(actual == (links if len(links) == 2 else links[0]), repr((snippet, actual)))
            for snippet in ("data[0];", "data[r];", "data[0..2][0];"):
                for i, symbol in enumerate(snippet):
                    if symbol in "[]":
                        at = code.index(snippet) + i
                        check(client.request("textDocument/documentHighlight", textDocument=document, position=point(code, at)) == [], snippet)
            for snippet, word in (("data[0..2][0];", ".."), ("u8[2] == u8[2]", "["), ("op[..](self", "[")):
                at = code.index(snippet) + snippet.index(word)
                check(client.request("textDocument/documentHighlight", textDocument=document, position=point(code, at)), snippet)