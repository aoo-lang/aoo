from __future__ import annotations

from pathlib import Path

from test_frontend import check
from lsp_checks.client import Message, server
from lsp_checks.project_queries import refused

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


def operator_paths(compiler: Path, root: Path) -> None:
    path = root / "operator_paths.aoo"
    code = """type Vec2 {
    u8* data;
    Vec2 op+(self, Vec2 other) => {data = self.data};
    u8* op[](self, usize index) => self.data + index;
    bool op if(self) => true;
    op i32(~self) => 0;
}
type V = Vec2;
/// [`Vec2:op+`] [`Vec2:op[]`] [`Vec2:op if`] [`V:op[]`]
/// [`Vec2:op-`] [`Absent:op[..]!`] [`Vec2:op i32`]
void show() {}"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(len(issues) == 2, repr(issues))
        for name in ("Vec2:op-", "Absent:op[..]!"):
            check(any(d["severity"] == 2 and d["code"] == "doc.unknown-path"
                      and d["range"] == span(code, code.index(name), name) for d in issues), repr(issues))
        uri = path.as_uri()
        exact(client, path, code, "show()", "show", "void show()",
              f"[`Vec2:op+`]({uri}#L3) [`Vec2:op[]`]({uri}#L4) [`Vec2:op if`]({uri}#L5) [`V:op[]`]({uri}#L4)\n"
              "`Vec2:op-` `Absent:op[..]!` [`Vec2:op i32`]")


def destructors(compiler: Path, root: Path) -> None:
    path = root / "destructors.aoo"
    code = ("type M { i32 x; ~self { auto v = self.x; } }\n"
            "type N { i32 y; ~self! { self.y = 0; } }\n"
            "enum Result { Value(u32), else: Missing }\n"
            "void take(~M value, u32 result) {}\n"
            "void unwrap(~M first, ~Result input) { take(~first, input else return); }\n")
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        for snippet in ("~self {", "self.x"):
            exact(client, path, code, snippet, "self", "(local) ~M self")
        for snippet in ("~self!", "self.y"):
            exact(client, path, code, snippet, "self", "(local) ~N! self")
        at = code.index("else return") + len("else ")
        reply = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, at))
        check(reply and "// Destruction" in hover_sections_text(reply) and "M" in hover_sections_text(reply), repr(reply))
        lookup = code.index("input else")
        check(definition(client, path.as_uri(), code, lookup) == {
            "uri": path.as_uri(), "range": span(code, code.index("input)"), "input"),
        }, "The unwrapped argument lost its declaration")
        position = point(code, lookup)
        tokens = token_map(client, path.as_uri(), code)
        check(tokens[(position["line"], position["character"])] == Token("input", "aooConstant", False), repr(tokens))


def end_operator(compiler: Path, root: Path) -> None:
    path = root / "end_operator.aoo"
    code = """type Bytes {
    u8[] op[..](self, usize..usize range) => [];
    /// Gives the end of the byte sequence.
    usize op..(self) => 2;
}
/// Ends at [`Bytes:op..`].
u8[] tail(Bytes text) => text[1..];
usize direct(Bytes text) => Bytes:op..(text);
u8[] builtin(u8[] view) => view[..];
trait Window {
    u8[] op[..](self, usize..usize range);
    usize op..(self);
}
u8[] generic<type T>(T value) if Window in T => value[1..];"""
    uri = path.as_uri()
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        check(not (issues := client.diagnostics(path)), repr(issues))
        end = code.index("op..(self)")
        bracket = code.index("text[1..]") + len("text")
        implicit = bracket + len("[1")
        explicit = code.index("Bytes:op..(text)") + len("Bytes:")
        builtin = code.index("view[..]") + len("view[")
        generic = code.index("value[1..]") + len("value[1")
        trait = code.rindex("op..(self)")
        for at, expected in ((implicit, "end = text.op..()"), (generic, "end = value.op..()"), (builtin, "end = view.len()")):
            hover(client, uri, code, at, "..", expected)
        for at, target, name in ((implicit, end, "op.."), (explicit, end, "op.."), (explicit + 2, end, "op.."), (generic, trait, "op.."),
                                 (bracket, code.index("op[..]"), "op[..]")):
            check(definition(client, uri, code, at) == {"uri": uri, "range": span(code, target, name)},
                  repr((at, definition(client, uri, code, at))))
        check(definition(client, uri, code, builtin) is None, "builtin slice has an operator definition")
        exact(client, path, code, "Bytes:op..(text)", "op..", "usize Bytes:op..(self)", "Gives the end of the byte sequence.")
        exact(client, path, code, "tail(Bytes", "tail", "u8[] tail(Bytes text)", f"Ends at [`Bytes:op..`]({uri}#L4).")
        document = {"uri": uri}
        refs = client.request("textDocument/references", textDocument=document, position=point(code, end),
                              context={"includeDeclaration": False})
        for at, name in ((implicit, ".."), (explicit, "op..")):
            check({"uri": uri, "range": span(code, at, name)} in refs, repr(refs))
        colors = token_map(client, uri, code)
        for at, declaration in ((end, True), (explicit, False)):
            pos = point(code, at)
            check(colors.get((pos["line"], pos["character"])) == Token("op..", "aooOperator", declaration), repr(colors))
        outline = client.request("textDocument/documentSymbol", textDocument=document)
        check(any(item["name"] == "op.." for item in outline[0]["children"]), repr(outline))
        refused(client, "textDocument/prepareRename", "operators", textDocument=document, position=point(code, implicit))


def operators(compiler: Path, root: Path) -> None:
    path = root / "operators.aoo"
    code = """type Num {
    dup = auto;
    /// Truth test.
    bool op if(self) => true;
    op i64(~self) => 1;
    bool op>(self, Num other) => false;
    bool op==(self, Num other) => true;
    Num op+(self, Num other) => {};
    u32 value = 0;
    u32* op[](self, usize index) => &self.value;
    u32*~>void op in(self) { yield &self.value; }
}
type Gate { bool op if(self) => true; }
void f(Num! a, Num b, i64! i, i64 j, u8 small, i32*? p, Gate gate) {
    if a { a += b; }
    for (i32! k = 0; b; k++) { break; }
    auto sum = a+b;
    auto index = a[0];
    auto iter = in a;
    for auto n in b { auto item = n; }
    Num:op+(a, b); Num:op if(a); Num:op in(b);
    bool different = gate && b;
    bool inverted = !b;
    bool both = b && true;
    bool either = false || b;
    bool present = p && true;
    bool fallback = false || p;
    bool mixed = p || b;
    bool repeated = b && b;
    bool plain = true && false;
    bool equal = a != b;
    bool ge = a >= b;
    i64 cast = Num {} as i64;
    if i < j { i += j; }
    bool ne = i != j;
    bool le = i <= j;
    auto negative = -j;
    auto shift = j << small;
    i++;
    missing;
}"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(len(issues) == 1 and issues[0]["code"] == "type.unknown-name", repr(issues))
        marked = token_map(client, path.as_uri(), code)
        for snippet, word in (("if a", "if"), ("for (", "for"), ("!b", "!"), ("op if", "op if")):
            exact(client, path, code, snippet, word, "bool Num:op if(self)", "Truth test.")
        for snippet, word in (("b &&", "&&"), ("false || b", "||")):
            exact(client, path, code, snippet, word, f"bool Num:op if(self)\nbool bool:op{word}(self, bool other)",
                  "Truth test.\n\nBuilt-in operator.")
        for snippet, word in (("p &&", "&&"), ("false || p", "||")):
            exact(client, path, code, snippet, word, f"bool i32*?:op if(self)\nbool bool:op{word}(self, bool other)",
                  "Built-in operator.")
        exact(client, path, code, "p || b", "||",
              "bool i32*?:op if(self)\nbool Num:op if(self)\nbool bool:op||(self, bool other)",
              "Truth test.\n\nBuilt-in operator.")
        exact(client, path, code, "b && b", "&&", "bool Num:op if(self)\nbool bool:op&&(self, bool other)",
              "Truth test.\n\nBuilt-in operator.")
        exact(client, path, code, "true && false", "&&", "bool bool:op&&(self, bool other)", "Built-in operator.")
        for snippet, word, signature in (
            ("a += b", "+=", "Num Num:op+(self, Num other)"),
            ("a != b", "!=", "bool Num:op==(self, Num other)"),
            ("a >= b", ">=", "bool Num:op>(self, Num other)\nbool Num:op==(self, Num other)"),
        ):
            exact(client, path, code, snippet, word, signature)
        exact(client, path, code, "as i64", "as", "Num:op i64(~self)", expression="Num as i64")
        for snippet, word, signature in (
            ("if i <", "if", "bool bool:op if(self)"),
            ("i < j", "<", "bool i64:op<(self, i64 other)"),
            ("i += j", "+=", "i64 i64:op+(self, i64 other)"),
            ("i != j", "!=", "bool i64:op==(self, i64 other)"),
            ("i <= j", "<=", "bool i64:op<(self, i64 other)\nbool i64:op==(self, i64 other)"),
            ("-j", "-", "i64 i64:op-(self)"), ("j <<", "<<", "i64 i64:op<<(self, u8 other)"),
            ("i++", "++", "void i64:op++(self!)"),
        ):
            exact(client, path, code, snippet, word, signature, "Built-in operator.")
            offset = code.index(snippet) + snippet.index(word)
            pos = point(code, offset)
            check((pos["line"], pos["character"]) not in marked, repr(pos))
            # At the first '+' of i++ the caret also touches the end of i.
            inside = offset + len(word) - 1
            check(definition(client, path.as_uri(), code, inside) is None, f"unexpected definition for {snippet}")
        check(definition(client, path.as_uri(), code, code.index("i++") + 1) ==
              {"uri": path.as_uri(), "range": span(code, code.index("i, i64"), "i")}, "lost adjacent name definition")
        check(definition(client, path.as_uri(), code, code.index(">=")) ==
              {"uri": path.as_uri(), "range": span(code, code.index("op>"), "op>")}, "changed comparison definition")
        for name in ("op+", "op>", "op==", "op[]", "op if", "op in", "op i64"):
            for offset in range(code.index(name), code.index(name) + len(name)):
                check(definition(client, path.as_uri(), code, offset) is None, f"self-link on {name}")
        for snippet, word, target in (
            ("a+b", "+", "op+"), ("a += b", "+=", "op+"), ("Num:op+", "op+", "op+"),
            ("a != b", "!=", "op=="), ("as i64", "as", "op i64"),
            ("a[0]", "[", "op[]"), ("a[0]", "]", "op[]"),
            ("if a", "if", "op if"), ("for (", "for", "op if"), ("!b", "!", "op if"),
            ("b && true", "&&", "op if"), ("b && b", "&&", "op if"), ("Num:op if", "op if", "op if"),
            ("in a;", "in", "op in"), ("n in b", "in", "op in"), ("Num:op in", "op in", "op in"),
        ):
            start = code.index(snippet) + snippet.index(word)
            expected: Message = {"uri": path.as_uri(), "range": span(code, code.index(target), target.split()[0])}
            for offset in (start, start + len(word) - 1):
                actual = definition(client, path.as_uri(), code, offset)
                check(actual == expected, f"{snippet} at {offset}: {actual} != {expected}")
        for snippet in ("gate && b", "true && false"):
            offset = code.index(snippet) + snippet.index("&&")
            check(definition(client, path.as_uri(), code, offset) is None, f"guessed operator for {snippet}")

    with server(compiler, root, capabilities={"textDocument": {"definition": {"linkSupport": True}}}) as client:
        client.open(path, code)
        uri = path.as_uri()
        check(definition(client, uri, code, code.index("op+")) is None, "operator declaration is a link")
        for snippet, word, target in (("a+b", "+", "op+"), ("a[0]", "]", "op[]"), ("Num:op if", "op if", "op if")):
            start = code.index(snippet) + snippet.index(word)
            destination = span(code, code.index(target), target.split()[0])
            actual = definition(client, uri, code, start)
            check(actual == [{"originSelectionRange": span(code, start, word), "targetUri": uri,
                              "targetRange": destination, "targetSelectionRange": destination}], f"{snippet}: {actual}")


def operator_name_hovers(compiler: Path, root: Path) -> None:
    path = root / "operator_name_hovers.aoo"
    code = """type A {
    dup = auto;
    u8 item = 0;
    /// Reads the items.
    u8*~>void op in(self) { yield &self.item; }
    /// Writes the items.
    u8!*~>void op\tin!(self!) { yield &self.item!; }
    /// Tests the value.
    bool op if(self) => true;
    A op  +(self, A other) => {};
    u8* op [](self, usize index) => &self.item;
    bool op<<type T>(self, T other) => true;
    A op /* split */ -(self) => {};
    A op
    *(self, A other) => {};
    op u32(~self) => 1;
    op /* target */ u64*?(~self) => void;
}
void use(A a, A! b) {
    A:op in(a);
    A:op\tin!(b!);
    A:op if(a);
    A:op  +(a, b);
    A:op [](a, 0);
    A:op<<u8>(a, 1);
    A:op /* split */ -(a);
    A:op
    *(a, b);
}
"""
    uri = path.as_uri()
    with server(compiler, root, capabilities=MARKDOWN, stdio=True) as client:
        client.open(path, code)
        check(not (issues := client.diagnostics(path)), repr(issues))

        def at_hover(offset: int) -> Message | None:
            return client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))

        def check_name(at: int, name: str, signature: str, docs: str = "") -> None:
            first = at_hover(at)
            check(first and signature in hover_text(first), repr((name, first)))
            assert first
            check(docs in hover_text(first), repr(first))
            for delta in range(len(name)):
                answer = at_hover(at + delta)
                check(answer is not None and answer == first and answer["range"] == span(code, at, name), repr((name, delta, answer)))
            check(at_hover(at + len(name)) is None, f"Operator hover spills past {name!r}")

        for name, signature, docs in (
            ("op in", "A:op in(self)", "Reads the items."),
            ("op\tin!", "A:op\tin!(self!)", "Writes the items."),
            ("op if", "A:op if(self)", "Tests the value."),
            ("op  +", "A:op  +(self, A other)", ""),
            ("op []", "A:op [](self, usize index)", ""),
            ("op<", "A:op<<type T>", ""),
        ):
            declaration = code.index(name)
            reference = code.index("A:" + name) + len("A:")
            check_name(declaration, name, signature, docs)
            check_name(reference, name, signature, docs)
            check(definition(client, uri, code, declaration) is None, f"Declaration links to itself: {name}")
            target = "op<" if name == "op<" else "op"
            check(definition(client, uri, code, reference) == {"uri": uri, "range": span(code, declaration, target)}, name)
        for spelling, suffix in (("op /* split */ -", "-"), ("op\n    *", "*")):
            for at in (code.index(spelling), code.index("A:" + spelling) + len("A:")):
                first = at_hover(at)
                second = at_hover(at + len(spelling) - 1)
                check(first and second and first["contents"] == second["contents"], repr((spelling, first, second)))
                assert first and second
                check(first["range"] == span(code, at, "op") and second["range"] == span(code, at + len(spelling) - 1, suffix), spelling)
                for offset in range(at + 2, at + len(spelling) - 1):
                    check(at_hover(offset) is None, f"Hover in trivia of {spelling!r}")
        at = code.index("op u32")
        signature = at_hover(at)
        check(signature and signature == at_hover(at + 2) and "A:op u32(~self)" in hover_text(signature), repr(signature))
        assert signature
        check(signature["range"] == span(code, at, "op "), repr(signature))
        hover(client, uri, code, at + 3, "u32", "An unsigned 32-bit integer")

        at = code.index("op /* target */")
        signature = at_hover(at)
        check(signature and "A:op /* target */ u64*?(~self)" in hover_text(signature), repr(signature))
        assert signature
        check(signature["range"] == span(code, at, "op") and at_hover(at + 2) is None, repr(signature))
        target = code.index("u64*?", at)
        hover(client, uri, code, target, "u64", "An unsigned 64-bit integer")
        hover(client, uri, code, target + len("u64"), "*", "Pointer to `u64`.")
        hover(client, uri, code, target + len("u64*"), "?", "Makes the pointer nullable: `u64*`.")


def iteration_hovers(compiler: Path, root: Path) -> None:
    path = root / "iteration_hovers.aoo"
    uri = path.as_uri()
    base = """trait Marker {}
type Bag {
    u8 cell = 0;
    /// Reads the items in order.
    u8*~>void op in(self) { yield &self.cell; }
    /// Writes the items in order.
    u8!*~>void op in!(self!) { yield &self.cell!; }
    trait Marker {}
}
type Twin {
    u8 cell = 0;
    /// Reads the items in order.
    u8*~>void op in(self) { yield &self.cell; }
}
type WriteOnly {
    u8 cell = 0;
    u8!*~>void op in!(self!) { yield &self.cell!; }
}
type Future {
    u8~>void op in(self) { yield 1; }
}
type Generic<type Element> {
    Element value;
    Element*~>void op in(self) { yield &self.value; }
}
u8~>^ numbers() { for { yield 1; } }
void examples(Bag! bag, u8[2]! array, u8![] slice, Future future) {
    auto read = in bag;
    auto write = in bag!;
    for auto item in bag {}
    for auto! change in bag! {}
    Future:op in(future);
    auto pending = in future;
    auto items = in array;
    auto writable = in array!;
    auto view = in slice;
    for auto arrayItem in array {}
    for auto! mutableItem in array! {}
    for auto! sliceItem in slice {}
    u8 first = 0; u8 last = 4;
    auto half = in first..last;
    auto closed = in first..=last;
    for u8 index in 0..3 {}
    for u8 closedIndex in 0..=3 {}
    for auto n in numbers() { break; }
    for void in numbers() { break; }
    auto same = in numbers();
    bool exists = Marker in Bag;
}
void declared<type U>(Bag known, Generic<U> storage, U~>^ iterator, U![] view) {
    for auto item in known {}
    auto specialized = in storage;
    for auto element in iterator { break; }
    auto sliceIter = in view;
}
void packed<type... Ts>(Ts... args) { for auto element in args {} }
void inspect<type T>(T source) { auto gained = in source; for auto item in source {} }
void missing(WriteOnly! writable, Twin! readable) {
    WriteOnly local {};
    in writable;
    in writable!;
    in readable!;
    for auto blocked in writable {}
    for auto! allowed in writable! {}
    for auto denied in readable! {}
    for auto element in local {}
}
"""
    calls = (
        "void a(Bag value) { inspect<Bag>(value); packed(1u8, 2u8); }\n",
        "void b(Twin value) { inspect<Twin>(value); }\n",
        "void c(u8[] value) { inspect<u8[]>(value); }\n",
    )
    granted = {
        "op in(self) { yield &self.cell; }": "u8*~>void Bag:op in(self)",
        "op in!(self!)": "u8!*~>void Bag:op in!(self!)",
        "op in(self) { yield 1; }": "u8~>void Future:op in(self)",
    }
    reports = ("Reads the items in order.", "Writes the items in order.")
    cases = (
        ("in bag;", granted["op in(self) { yield &self.cell; }"], reports[0], "op in(self) { yield &self.cell; }"),
        ("item in bag", granted["op in(self) { yield &self.cell; }"], reports[0], "op in(self) { yield &self.cell; }"),
        ("in bag!;", granted["op in!(self!)"], reports[1], "op in!(self!)"),
        ("change in bag!", granted["op in!(self!)"], reports[1], "op in!(self!)"),
        ("in future;", granted["op in(self) { yield 1; }"], "", "op in(self) { yield 1; }"),
        ("item in known", granted["op in(self) { yield &self.cell; }"], reports[0], "op in(self) { yield &self.cell; }"),
        ("in storage", ("Element*~>void Generic<Element>:op in(self)", "Element = U"), "", "op in(self) { yield &self.value; }"),
        ("in array;", "u8*~>void u8[2]:op in(self)", "Built-in operator.", ""),
        ("in array!;", "u8!*~>void u8[2]:op in!(self!)", "Built-in operator.", ""),
        ("in slice;", "u8!*~>void u8![]:op in(~self)", "Built-in operator.", ""),
        ("arrayItem in array", "u8*~>void u8[2]:op in(self)", "Built-in operator.", ""),
        ("mutableItem in array!", "u8!*~>void u8[2]:op in!(self!)", "Built-in operator.", ""),
        ("sliceItem in slice", "u8!*~>void u8![]:op in(~self)", "Built-in operator.", ""),
        ("in view;", "U!*~>void U![]:op in(~self)", "Built-in operator.", ""),
        ("in first..last", "u8*~>void u8..u8:op in(~self)", "Built-in operator.", ""),
        ("in first..=last", "u8*~>void u8..=u8:op in(~self)", "Built-in operator.", ""),
        ("in 0..3", "u8*~>void u8..u8:op in(~self)", "Built-in operator.", ""),
        ("in 0..=3", "u8*~>void u8..=u8:op in(~self)", "Built-in operator.", ""),
        ("n in numbers()", "in u8~>^ → u8~>^", "Resumes the iterator and binds each yielded value to the loop variable.", ""),
        ("void in numbers()", "in u8~>^ → u8~>^", "Resumes the iterator and discards each yielded value.", ""),
        ("in numbers();", "in u8~>^ → u8~>^", "Returns the iterator itself.", ""),
        ("element in iterator", "in U~>^ → U~>^", "Resumes the iterator and binds each yielded value to the loop variable.", ""),
    )
    with server(compiler, root, capabilities=MARKDOWN, stdio=True) as client:
        previous = None
        for version, active in enumerate(((), (0,), (2,), (0, 1), (0, 1, 2), (2, 1, 0), ()), 1):
            code = base + "".join(calls[i] for i in active)
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            invalid = (
                ("op in(self) { yield 1; }", "type.iteration-result"),
                ("in writable;", "type.iterable"),
                ("in readable!;", "type.iterable"),
                ("blocked in writable", "type.iterable"),
                ("denied in readable!", "type.iterable"),
                ("element in local", "type.iterable"),
            )
            expected_issues = sorted((point(code, code.index(snippet))["line"], kind) for snippet, kind in invalid)
            issues = [issue for issue in client.diagnostics(path, version) if issue["severity"] == 1]
            actual_issues = sorted((issue["range"]["start"]["line"], str(issue["code"])) for issue in issues)
            check(actual_issues == expected_issues, repr(issues))
            for snippet, signature, docs, target in cases:
                exact(client, path, code, snippet, "in", signature, docs)
                at = code.index(snippet) + snippet.index("in")
                expected = {"uri": uri, "range": span(code, code.index(target), "op")} if target else None
                for offset in (at, at + 1):
                    check(definition(client, uri, code, offset) == expected, snippet)
            for snippet in ("in writable;", "blocked in writable", "in readable!;", "denied in readable!", "element in local"):
                at = code.index(snippet) + snippet.index("in")
                for offset in (at, at + 1):
                    result = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
                    check(result is None and definition(client, uri, code, offset) is None, repr((snippet, result)))
            for snippet in ("in writable!;", "allowed in writable!"):
                exact(client, path, code, snippet, "in", "u8!*~>void WriteOnly:op in!(self!)")
                at = code.index(snippet) + snippet.index("in")
                target = code.index("op in!", code.index("type WriteOnly"))
                check(definition(client, uri, code, at) == {"uri": uri, "range": span(code, target, "op")}, snippet)
            pack_at = code.index("in args")
            hover(client, uri, code, pack_at, "in", "Expands the parameter pack")
            check(definition(client, uri, code, pack_at) is None, "A pack loop got an operator definition")
            trait_at = code.index("Marker in Bag") + len("Marker ")
            trait = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, trait_at))
            check(trait and "Marker in Bag" in hover_text(trait) and "op in" not in hover_text(trait), repr(trait))
            loop_at = code.index("item in bag") + len("item ")
            highlights = client.request("textDocument/documentHighlight", textDocument={"uri": uri}, position=point(code, loop_at))
            check(span(code, loop_at, "in") in [item["range"] for item in highlights]
                  and span(code, trait_at, "in") not in [item["range"] for item in highlights], repr(highlights))
            tokens_at = token_map(client, uri, code)
            pos = point(code, loop_at)
            check((pos["line"], pos["character"]) not in tokens_at, "The iteration keyword acquired an operator color")
            dynamic: list[str] = []
            for ctx in ("in source;", "item in source"):
                at = code.index(ctx) + ctx.index("in")
                result = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at + 1))
                if not active:
                    check(result is None and definition(client, uri, code, at + 1) is None, repr((ctx, result)))
                    first = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
                    check(first is None and definition(client, uri, code, at) is None, repr((ctx, first)))
                    continue
                check(result and result["range"] == span(code, at, "in"), repr(result))
                display = hover_sections_text(result)
                check(display.count("if (") == len(active), display)
                for i, name in enumerate(("Bag", "Twin", "u8[]")):
                    check((f"if (T = {name})" in display) == (i in active), display)
                expected = [{"uri": uri, "range": span(code, code.index("op in(self)", code.index("type " + name)), "op")}
                            for i, name in enumerate(("Bag", "Twin")) if i in active]
                check(definition(client, uri, code, at + 1) == (expected if len(expected) > 1 else next(iter(expected), None)), repr((ctx, display)))
                check((reports[0] in display) == (bool(active) and 2 not in active), display)
                check(("Built-in operator." in display) == (active == (2,)), display)
                dynamic.append(display)
            if version == 5:
                previous = dynamic
            if version == 6:
                check(previous == dynamic, repr((previous, dynamic)))


def prefix_operator_hovers(compiler: Path, root: Path) -> None:
    path = root / "prefix_operator_hovers.aoo"
    source = """type Box<type Item> {
    Item![] storage;
    public void clear(self!) { /* 中文𐐀 */ ~self.storage[0]; }
}
void probe<type Arg>(Arg input, Arg! input2, Arg* ptr, Arg!* writable, Arg** outer, Arg![] elements) {
    Arg value = input; Arg! mut = input2;
    /* 中文𐐀 */ Arg* addr = &value;
    Arg!* granted = &(mut!);
    Arg* viewed = &(mut);
    Arg* nested = &*ptr;
    Arg* indexed = &elements[0];
    Arg read = *ptr;
    Arg write = *writable;
    Arg* inner = *outer;
    Arg twice = **outer;
    Arg same = +value;
    Arg local = value;
    ~local;
    Arg flipped = !value;
    Arg sum = value + read;
    Arg product = value * read;
    Arg bits = value & read;
    bool equal = value == read;
}
type Pointer<type Element> = Element*;
type Wrapped<type Element> = Pointer<Element>;
void typeShapes<type Arg>(Wrapped<Arg> p, (Arg*) grouped, Arg*? nullable, Arg left, Arg right) {
    Arg aliasRead = *p;
    Arg groupedRead = *grouped;
    if nullable { Arg present = *nullable??; }
    Arg compound = +(left + right);
}
void concrete(u8 input, u8! input2, u8* p) {
    u8 value = input; u8! mut = input2;
    u8* addr = &value;
    u8!* granted = &mut!;
    u8 unchanged = +value;
    u8 literal = +1u8;
    u8 folded = +1;
    u8 twoLiterals = (+1u8 + 2u8);
    u8 dereferenced = *p;
    ~unchanged;
}
void acrossLines() {
    u8[
        2
    ] box = u8[2] [1, 2];
    auto address = &box;
}
void take(~u8 consumed) { ~consumed; }
void markers() { u8 input = 4; take(~input); }
type Number {
    i32 op-(self) => 0;
    i32 op+(self, Number other) => 0;
}
void overloads(Number n, Number m) { -n; n + m; }
type Empty { ~self {} }
void invalid() { &1u8; *1u8; +true; ~1u8; }
"""

    def instance(type_name: str) -> str:
        return (f"void use{type_name}(Box<{type_name}>! box, {type_name} v, {type_name}! u, "
                f"{type_name}* p, {type_name}!* q, {type_name}** r, {type_name}![] s, {type_name}*? n) "
                f"{{ box.clear(); probe<{type_name}>(v, u!, p, q, r, s); typeShapes<{type_name}>(p, p, n, v, v); }}\n")

    take_address = "Takes the address of the place."
    mutable_address = "Takes the address of the place with mutable access."
    dereference = "Accesses the place pointed to by the pointer."
    plus = "Returns the operand unchanged."
    destroy = "Destroys the value of the place immediately."
    chain = "".join(f"    auto level{i + 1} = level{i} + level{i};\n" for i in range(24))
    source += "void repeated(u32 level0) {\n" + chain + "    u32 value = +level24;\n}\n"
    examples = (
        ("~self.storage[0]", "~", "~Item → void", destroy),
        ("&value", "&", "&Arg → Arg*", take_address),
        ("&(mut!)", "&", "&Arg! → Arg!*", mutable_address),
        ("&(mut)", "&", "&Arg → Arg*", take_address),
        ("&*ptr", "&", "&Arg → Arg*", take_address),
        ("&elements[0]", "&", "&Arg → Arg*", take_address),
        ("read = *ptr", "*", "*Arg* → Arg", dereference),
        ("*writable", "*", "*Arg!* → Arg", dereference),
        ("*outer;", "*", "*Arg** → Arg*", dereference),
        ("**outer", "*", "*Arg* → Arg", dereference),
        ("+value", "+", "+Arg → Arg", plus),
        ("~local", "~", "~Arg → void", destroy),
        ("aliasRead = *p", "*", "*Wrapped<Arg> → Arg", dereference),
        ("*grouped", "*", "*(Arg*) → Arg", dereference),
        ("*nullable??", "*", "*Arg* → Arg", dereference),
        ("u8* addr = &value", "&", "&u8 → u8*", take_address),
        ("&mut!", "&", "&u8! → u8!*", mutable_address),
        ("u8 unchanged = +value", "+", "+u8 → u8", plus),
        ("+1u8", "+", "+u8 → u8", plus),
        ("+1;", "+", "+u8 → u8", plus),
        ("+level24", "+", "+u32 → u32", plus),
        ("u8 dereferenced = *p", "*", "*u8* → u8", dereference),
        ("~unchanged", "~", "~u8 → void", destroy),
        ("~consumed", "~", "~u8 → void", destroy),
        ("&box", "&", "&u8[ 2 ] → u8[ 2 ]*", take_address),
    )
    instances = ("", instance("u8"), instance("u32"), instance("u8") + instance("u32"), "")
    program: Message = {"name": "prefix-operators", "arguments": ["--no-std", path.name]}
    for plaintext in (False, True):
        with server(compiler, root, [program], capabilities=None if plaintext else MARKDOWN) as client:
            for version, suffix in enumerate(instances, 1):
                code = source + suffix
                if version == 1:
                    client.open(path, code)
                else:
                    client.edit(path, version, code)
                issues = client.diagnostics(path, version)
                check({item["code"] for item in issues} ==
                      {"type.address-place", "type.dereference", "type.unary-operator", "type.void-place"}, repr(issues))
                for snippet, word, signature, docs in examples:
                    exact(client, path, code, snippet, word, signature, docs, plaintext=plaintext)
                    offset = code.index(snippet) + snippet.index(word)
                    check(not definition(client, path.as_uri(), code, offset), snippet)
                exact(client, path, code, "~self.storage[0]", "[", "Item* Item![]:op[](self, usize index)",
                      "Built-in operator.", plaintext=plaintext)
                exact(client, path, code, "~self.storage[0]", "storage", "(field) Item![] Box<Item>:storage",
                      plaintext=plaintext)
                folded = code.index("+1;")
                answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()},
                                        position=point(code, folded + 1))
                check(answer and answer["range"] == span(code, folded, "+1"), repr(answer))
                lines = hover_text(answer).splitlines()
                check(lines[0 if plaintext else 1] == "(literal) u8 = 1", repr(answer))
                for snippet, word, value in (("literal = +1u8", "1u8", 1), ("2u8)", "2u8", 2)):
                    offset = code.index(snippet) + snippet.index(word)
                    answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()},
                                            position=point(code, offset))
                    check(answer and answer["range"] == span(code, offset, word), repr(answer))
                    lines = hover_text(answer).splitlines()
                    check(lines[0 if plaintext else 1] == f"(literal) u8 = {value}", repr(answer))
                exact(client, path, code, "*outer", "*", "*Arg** → Arg*", dereference, plaintext=plaintext)
                exact(client, path, code, "if nullable", "if", "bool Arg*?:op if(self)", "Built-in operator.",
                      plaintext=plaintext)
                for within, pointee in ((3, "Arg"), (4, "Arg*")):
                    display = pointee if plaintext else f"`{pointee}`"
                    exact(client, path, code, "Arg** outer", "*", pointee + "*", f"Pointer to {display}.",
                          plaintext=plaintext, within=within)
                for snippet, word in (("~input", "~"), ("~u8", "~"), ("~self {}", "~"),
                                      ("&1u8", "&"), ("*1u8", "*"), ("+true", "+"), ("~1u8", "~")):
                    offset = code.index(snippet) + snippet.index(word)
                    answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset))
                    check(not answer, f"{snippet}: {answer}")
                for snippet, word, signature in (("-n", "-", "i32 Number:op-(self)"),
                                                 ("n + m", "+", "i32 Number:op+(self, Number other)")):
                    exact(client, path, code, snippet, word, signature, plaintext=plaintext)
                    offset = code.index(snippet) + snippet.index(word)
                    declaration = code.index("op" + word)
                    check(definition(client, path.as_uri(), code, offset) ==
                          {"uri": path.as_uri(), "range": span(code, declaration, "op" + word)}, snippet)
                if suffix:
                    def actual(signature: str) -> str:
                        return "\n".join(signature.replace("Arg", kind) + f" if (Arg = {kind})"
                                         for kind in ("u32", "u8") if f"use{kind}" in suffix)

                    exact(client, path, code, "+(left + right)", "+", actual("+Arg → Arg"), plus, plaintext=plaintext)
                    for snippet, word, signature in (
                        ("!value", "!", "Arg Arg:op!(self)"),
                        ("value + read", "+", "Arg Arg:op+(self, Arg other)"),
                        ("value * read", "*", "Arg Arg:op*(self, Arg other)"),
                        ("value & read", "&", "Arg Arg:op&(self, Arg other)"),
                        ("value == read", "==", "bool Arg:op==(self, Arg other)"),
                    ):
                        exact(client, path, code, snippet, word, actual(signature), "Built-in operator.", plaintext=plaintext)


def comparison_operators(compiler: Path, root: Path) -> None:
    path = root / "comparison_operators.aoo"
    code = """type Num { bool op<(self, Num other) => false; }
type Price { bool op==<type U>(self, U other) => true; }
trait AbovePrice { bool op><type T>(self, T other); }
type Budget { trait AbovePrice { bool op><type T>(self, T other) => false; } }
bool greater(Num a, Num b) => a > b;
bool different(Budget b, Price a) => b != a;
bool affordable(Price a, Budget b) => a <= b;
bool covers(Budget b, Price a) => b >= a;
bool direct(Price a, Budget b) => Price:op==<Budget>(a, b);
bool builtin(i32 a, i32 b) => a > b;
"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        uri = path.as_uri()
        marked = token_map(client, uri, code)
        greater = code.index("a > b") + 2
        different = code.index("b != a") + 2
        affordable = code.index("a <= b") + 2
        covers = code.index("b >= a") + 2
        order_declaration = code.rindex("op><")
        equality_declaration = code.index("op==")
        for offset, word, declaration, target, fragments in (
            (greater, ">", code.index("op<"), "op<", ("Num:op<",)),
            (different, "!=", equality_declaration, "op==", ("Price:op==", "U = Budget")),
            (affordable, "<=", order_declaration, "op>", ("op>", "Price:op==", "T = Price", "U = Budget")),
            (covers, ">=", order_declaration, "op>", ("op>", "Price:op==", "T = Price", "U = Budget")),
        ):
            start = point(code, offset)
            check(marked[start["line"], start["character"]] == Token(word, "operator", False), repr(start))
            for i in range(len(word)):
                check(definition(client, uri, code, offset + i) == {"uri": uri, "range": span(code, declaration, target)}, word)
            answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=start)
            check(answer and answer["range"] == span(code, offset, word), repr(answer))
            text = hover_text(answer)
            indices = [text.find(fragment) for fragment in fragments]
            check(all(index >= 0 for index in indices) and indices == sorted(indices), text)
        for snippet, word in (("a <= b", "<="), ("b >= a", ">=")):
            exact(client, path, code, snippet, word,
                  ("bool Budget:op><type T>(self, T other)\nbool Price:op==<type U>(self, U other)",
                   "T = Price\nU = Budget"))
        check(definition(client, uri, code, code.rindex("a > b") + 2) is None, "builtin comparison linked to an overload")
        equality_uses = client.request("textDocument/documentHighlight", textDocument={"uri": uri},
                                       position=point(code, equality_declaration))
        members = [(equality_declaration, "op=="), (different, "!="), (affordable, "<="), (covers, ">="),
                   (code.index("Price:op==") + len("Price:"), "op==")]
        check(equality_uses == [{"range": span(code, offset, word), "kind": 1} for offset, word in members], repr(equality_uses))
        order_uses = client.request("textDocument/documentHighlight", textDocument={"uri": uri},
                                    position=point(code, order_declaration))
        check(order_uses == [{"range": span(code, offset, word), "kind": 1}
                             for offset, word in ((order_declaration, "op>"), (affordable, "<="), (covers, ">="))],
              repr(order_uses))