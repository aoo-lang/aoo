from __future__ import annotations

from pathlib import Path

from test_frontend import ROOT, check
from lsp_checks.client import Message, server

from .support import Token, point, span, token_map, tokens, definition, hover_text, hover, check_use, MARKDOWN


def repository(compiler: Path) -> None:
    # Each use and destination is identified by a snippet containing the token.
    examples = ROOT / "tests" / "examples"
    std = ROOT / "std"
    run = ROOT / "tools" / "run"
    trait = run / "trait_parameters.aoo"
    operators = run / "operator_paths.aoo"
    runtime = std / "targets" / "x86_64-windows-msvc" / "runtime.h"
    output = std / "io" / "print.aoo"
    cases = [
        (std / "mem.aoo", "return obj", "obj", "aooConstant", "T!* obj", "T!* obj", std / "mem.aoo"),
        (examples / "helloworld.aoo", 'println("Hello', "println", "function", "void std:io:println<u8[auto]... Pieces, type... Ts>(Ts... args)", "void println", output),
        (examples / "json.aoo", "wrap(obj[i]", "wrap", "function", "wrap<type T>(T obj)", "wrap<type T>", examples / "json.aoo"),
        (examples / "parameters_and_pointers.aoo", "self.b", "b", "property", "(field) i32 A:b", "a, b", examples / "parameters_and_pointers.aoo"),
        (examples / "shared_ptr.aoo", "cb??->strongCount", "strongCount", "property", "(field) u64 ControlBlock<T>:strongCount", "u64 strongCount;", examples / "shared_ptr.aoo"),
        (examples / "shared_ptr.aoo", "return {cb =", "cb", "property", "(field) ControlBlock<T>!*? SharedPtr<T>:cb", "cb = void;", examples / "shared_ptr.aoo"),
        (examples / "trait_pointer.aoo", "->move", "move", "method", "void Move:move(self, u32 hours)", "void move(self, u32 hours);", examples / "trait_pointer.aoo"),
        (examples / "trait_pointer.aoo", "speed = 900", "speed", "property", "(field) u32 Plane:speed", "type Plane {\n    public u32 speed", examples / "trait_pointer.aoo"),
        (examples / "trait_pointer.aoo", "speed * hours", "speed", "property", "(field) u32 Car:speed", "type Car {\n    public u32 speed", examples / "trait_pointer.aoo"),
        (output, "aoo_stdout()", "aoo_stdout", "function", "aoo_stdout(void)", "aoo_stdout(void)", runtime),
        (std / "iterator.aoo", "Yielded(Y)", "Y", "typeParameter", "type Y", "type Y", std / "iterator.aoo"),
        (std / "mem.aoo", "allocRaw(T", "allocRaw", "function", "allocRaw(usize size)", "void*? allocRaw", std / "mem.aoo"),
        (std / "std.aoo", "eprintln(message)", "eprintln", "function", "void std:io:eprintln", "void eprintln", output),
        (std / "container/string.aoo", "Array<u8> bytes;", "Array", "struct", "import type std:container:Array<type T>", "type Array<", std / "container/array.aoo"),
        (run / "unwrap_blocks.aoo", "Failed(d)", "Failed", "enumMember", "Failed(Digit)", "Failed(Digit)", run / "unwrap_blocks.aoo"),
        (trait, "base.add<N := 21>", "N", "aooConstant", "i32 N := 2", "add<i32 N", trait),
        (trait, "value.scaled(factor", "factor", "aooConstant", "i32 factor := 2", "scaled(self, i32 factor", trait),
        (trait, "x := 40", "x", "aooConstant", "i32 x := N", "i32 x := N", trait),
        (operators, "op+<V :=", "V", "typeParameter", "type V", "op+<type V>(self", operators),
        (operators, "op+<U :=", "U", "typeParameter", "type U", "op+<type U>", operators),
    ]
    with server(compiler, ROOT) as client:
        check(client.capabilities["definitionProvider"] and client.capabilities["hoverProvider"], repr(client.capabilities))
        for path in sorted({row[0] for row in cases}):
            code = path.read_text("utf-8-sig")
            uri = path.as_uri()
            client.open(path, code)
            marked = token_map(client, uri, code)
            items = list(marked.values())
            for source, use, word, kind, signature, site, dest in cases:
                if source != path:
                    continue
                offset = code.index(use) + use.rindex(word)
                target = dest.read_text("utf-8-sig")
                start = target.index(site) + site.rindex(word)
                actual = definition(client, uri, code, offset)
                check(actual == {"uri": dest.as_uri(), "range": span(target, start, word)}, f"{path} {word}: {actual}")
                hover(client, uri, code, offset, word, signature)
                pos = point(code, offset)
                check(marked.get((pos["line"], pos["character"])) == Token(word, kind, False), f"{path} {word}: {pos}")
            if path.name == "iterator.aoo":
                check(Token("Step", "enum", True) in items and Token("Returned", "enumMember", True) in items, repr(items))
            if path.name == "helloworld.aoo":
                check(Token("i", "aooConstant", True) in items and Token("i", "aooConstant", False) in items, repr(items))
                check(Token("io", "namespace", False) in items, repr(items))
            client.close(path)
            check(definition(client, uri, code, 0) is None, "closed document retained its index")


def edits(compiler: Path, root: Path) -> None:
    path = root / "主 #.aoo"
    uri = path.as_uri()
    code = ("i32 twice(i32 n) => n + n;\r\n"
            "i32 main() { /* 😺 */ auto 数 = twice(n := 21); return 数; }\r\n"
            "void broken() { missing; }")
    with server(compiler, root) as client:
        client.open(path, code)
        check(client.diagnostics(path), "expected an error in a different function")
        items = tokens(client, uri, code)
        check(Token("n", "aooConstant", True) in items and Token("twice", "function", True) in items, repr(items))
        check(Token("数", "aooConstant", False) in items and not any(t.text == "missing" for t in items), repr(items))
        for word in ("n", "数", "twice"):
            site = code.index(word)
            use = code.index("n :=") if word == "n" else code.rindex(word)
            expected: Message = {"uri": uri, "range": span(code, site, word)}
            check(definition(client, uri, code, use) == expected, f"{word}: {expected}")
            hover(client, uri, code, use, word, "i32")
        result = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, code.index("+")))
        check(result["range"] == span(code, code.index("+"), "+") and result["contents"] == {
            "kind": "plaintext", "value": "i32 i32:op+(self, i32 other)\n\nBuilt-in operator."
        }, repr(result))
        check(definition(client, uri, code, code.index("missing")) is None, "guessed definition")
        check(client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, code.index("😺"))) is None, "comment hover")
        updated = "\r\n" + code.replace("twice", "doubleIt") + "\r\nvoid unfinished("
        client.edit(path, 2, updated)
        hover(client, uri, updated, updated.rindex("doubleIt"), "doubleIt", "i32 doubleIt(i32 n)")
        check(not any(t.text == "twice" for t in tokens(client, uri, updated)), "stale tokens")
        client.close(path)
        doc = {"uri": "untitled:Untitled-1"}
        client.send("textDocument/didOpen", {"textDocument": {**doc, "text": code, "version": 1, "languageId": "aoo"}})
        check(definition(client, doc["uri"], code, code.rindex("数")) == {
            "uri": doc["uri"], "range": span(code, code.index("数"), "数")
        }, "lost untitled URI")


def trait_path_calls(compiler: Path, root: Path) -> None:
    path = root / "trait_path_calls.aoo"
    uri = path.as_uri()
    declarations = ("trait Source { i32 read(self, i32 amount); i32 op-(self); }\n"
                    "type Value { trait Source { i32 read(self, i32 n) => n; i32 op-(self) => 1; } }\n")
    code = (declarations + "i32 use(Value v) => Source:read(v, amount := 3);\n"
            "i32 explicit(Value v) => (Source in Value):read(v, amount := 4);\n"
            "i32 generic<Source T>(T v) => Source:read(v, amount := 3);")
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        marked = token_map(client, uri, code)
        check_use(client, path, code, marked, "Source:read", "Source", "trait Source", "interface", "trait Source")
        direct = code.index("Source:read") + len("Source:")
        explicit = code.index(":read(v, amount := 4)") + 1
        expected = definition(client, uri, code, explicit)
        check(expected and definition(client, uri, code, direct) == expected, repr(expected))
        for site in (direct, explicit):
            hover(client, uri, code, site, "read", "i32 Value:read(self, i32 n)")
        pos = point(code, direct)
        check(marked.get((pos["line"], pos["character"])) == Token("read", "method", False), repr(marked))
        highlights = client.request("textDocument/documentHighlight", textDocument={"uri": uri}, position=pos)
        check(highlights and all({"range": span(code, site, "read"), "kind": 1} in highlights for site in (direct, explicit)),
              repr(highlights))
        amount = code.index("amount := 3")
        check(definition(client, uri, code, amount) == {"uri": uri, "range": span(code, code.index("amount"), "amount")},
              "The named argument should point to the trait parameter.")

        incomplete = declarations + "i32 use(Value v) => Source:read("
        client.edit(path, 2, incomplete)
        check(client.diagnostics(path, 2), "expected a diagnostic for the incomplete call")
        site = incomplete.rindex("read")
        check(definition(client, uri, incomplete, site) == {"uri": uri, "range": span(incomplete, incomplete.index("read"), "read")},
              "The incomplete call should point to the trait requirement.")
        hover(client, uri, incomplete, site, "read", "i32 Source:read(self, i32 amount)")

        operator = declarations + "i32 use(Value v) => Source:op-("
        client.edit(path, 3, operator)
        check(client.diagnostics(path, 3), "expected a diagnostic for the incomplete operator call")
        site = operator.rindex("op-")
        check(definition(client, uri, operator, site) == {"uri": uri, "range": span(operator, operator.index("op-"), "op-")},
              "The incomplete operator call should point to the trait operator.")
        hover(client, uri, operator, site, "op-", "op-")


def members(compiler: Path, root: Path) -> None:
    path = root / "members.aoo"
    uri = path.as_uri()
    code = ("trait Speed { i32 speed; }\n"
            "i32 speedOf(Speed* vehicle) => vehicle->speed;\n"
            "type B { i32 op+(self, i32 n) => n; }\n"
            "enum Maybe { Some(i32), else: None }\n"
            "i32 main() { B b {}; Maybe m = Maybe:Some(1); return b + 1; }")
    with server(compiler, root) as client:
        client.open(path, code)
        check(not client.diagnostics(path), "unexpected member diagnostics")
        items = tokens(client, uri, code)
        for use, target, kind, signature in (
            ("speed", "speed", "property", "(field) i32 Speed:speed"),
            ("+", "op+", "operator", "i32 B:op+(self, i32 n)"),
            ("Some", "Some", "enumMember", "Some(i32)"),
        ):
            actual = definition(client, uri, code, code.rindex(use))
            check(actual == {"uri": uri, "range": span(code, code.index(target), target)}, f"{use}: {actual}")
            hover(client, uri, code, code.rindex(use), use, signature)
            check(Token(use, kind, False) in items and Token(target, "aooOperator" if kind == "operator" else kind, True) in items, repr(items))
        generic = ("type Car { public i32 speed; } type Box<type T> { public T value; }\n"
                   "i32 main() { auto a = Box<Car> {value = Car {speed = 42}}; return a.value.speed; }")
        client.edit(path, 2, generic)
        hover(client, uri, generic, generic.index("a.value"), "a", "Box<Car>")


def boundaries(compiler: Path, root: Path) -> None:
    path = root / "boundaries.aoo"
    uri = path.as_uri()
    code = ("type A { public i32 x; }\n"
            "i32 foo() => 1;\n"
            "i32 f(A a) { i32 abc = a.x + foo(); return abc; }")
    with server(compiler, root) as client:
        client.open(path, code)
        marked = token_map(client, uri, code)
        for use, word, target, kind, signature in (
            ("return abc", "abc", "i32 abc", "aooConstant", "i32 abc"),
            ("+ foo()", "foo", "i32 foo", "function", "i32 foo()"),
            ("a.x", "a", "A a", "aooConstant", "A a"),
        ):
            check_use(client, path, code, marked, use, word, target, kind, signature)
        call = code.rindex("foo()")
        for offset in (call + 3, call + 4):
            answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
            check(answer is None, repr(answer))
        incomplete = code.removesuffix("; }")
        client.edit(path, 2, incomplete)
        check_use(client, path, incomplete, token_map(client, uri, incomplete), "return abc", "abc", "i32 abc", "aooConstant", "i32 abc")


def patterns_and_fields(compiler: Path, root: Path) -> None:
    path = root / "fields.aoo"
    code = ("enum E { Some(i32), None }\n"
            "i32 f(E e) => match e { Some(n) => n; None => 0; };\n"
            "type Box<type T, i32 K> { public T value; }\n"
            "type Q { ~self {} }\n"
            "type W { public Q q; }\n"
            "void drop(W w) ~w.q {}\n"
            "type A { public i32 first, count; i32 op-(self) => -self.first; }\n"
            "i32 main() { Box<T := i32, K := 3> box {value = 4}; A p {first = 1, count = 2}; "
            "auto {n = first, count} = p; return A:op-(p) + n + count; }")
    with server(compiler, root) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        marked = token_map(client, path.as_uri(), code)
        for use, word, target, kind, signature in (
            ("Some(n)", "Some", "Some(i32)", "enumMember", "Some(i32)"),
            ("None =>", "None", ", None", "enumMember", "None"),
            ("T :=", "T", "type T", "typeParameter", "type T"),
            ("K :=", "K", "i32 K", "aooConstant", "i32 K"),
            ("n = first", "first", "i32 first", "property", "(field) i32 A:first"),
            ("~w.q", "q", "Q q", "property", "(field) Q W:q"),
            ("A:op-", "op-", "op-(self)", "aooOperator", "i32 A:op-(self)"),
        ):
            check_use(client, path, code, marked, use, word, target, kind, signature)
        hyphen = code.index("-(p)")
        check(definition(client, path.as_uri(), code, hyphen) == {
            "uri": path.as_uri(), "range": span(code, code.index("op-"), "op-")
        }, "split operator path")


def reflection(compiler: Path, root: Path) -> None:
    path = root / "reflection.aoo"
    uri = path.as_uri()
    code = ("type P { public u64 id; }\n"
            "usize n = P:type:size;\n"
            "enum E as u16 { A, B }\n"
            "u16 tag(E e) => E:enum:tag_of(e);\n"
            "auto s = P:id;\n"
            "void handles() { P:id; auto name = P:id:name; }")
    with server(compiler, root) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(any(issue["range"]["start"]["line"] == 4 for issue in issues), repr(issues))
        for word, type_name in (("size", "usize"), ("tag_of", "u16")):
            start = code.index(":" + word) + 1
            for offset in (start, start + len(word) - 1):
                answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
                check(answer and answer["range"] == span(code, start, word), f"{word}: {answer}")
                check(hover_text(answer) == type_name, repr(answer))
                check(definition(client, uri, code, offset) is None, f"unexpected declaration of {word}")
        marked = token_map(client, uri, code)
        for use in ("s = P:id", "{ P:id", "P:id:name"):
            check_use(client, path, code, marked, use, "id", "u64 id", "property", "(field) u64 P:id")


def generic_patterns(compiler: Path, root: Path) -> None:
    path = root / "generic_patterns.aoo"
    uri = path.as_uri()
    source = ("enum M<type T> { Some(T), None }\n"
              "T take<type T>(M<T> v, T d) => match v { None => d; Some(n) => n; };\n"
              "type Holder<type T> { public M<T> m; "
              "public T get(self, T fallback) => match self.m { None => fallback; Some(x) => x; }; }\n"
              "i32 unknown<type U>(U u) => match u { None => 0; Some(y) => 1; };\n")
    call = "i32 use(M<i32> v, Holder<i32> h) => take<i32>(v, 0) + h.get(0);"
    with server(compiler, root) as client:
        for version, code in enumerate((source, source + call, source), 1):
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            marked = token_map(client, uri, code)
            for use, word, site in (
                ("None => d", "None", ", None"),
                ("Some(n)", "Some", "Some(T)"),
                ("None => fallback", "None", ", None"),
                ("Some(x)", "Some", "Some(T)"),
            ):
                check_use(client, path, code, marked, use, word, site, "enumMember", word)
            for use in ("None => 0", "Some(y)"):
                offset = code.index(use)
                pos = point(code, offset)
                check(definition(client, uri, code, offset) is None, f"guessed variant for {use}")
                check((pos["line"], pos["character"]) not in marked, f"guessed token for {use}")


def shared_bindings(compiler: Path, root: Path) -> None:
    path = root / "shared_bindings.aoo"
    code = ("enum E { A(i32), B(i32), D(i32) }\n"
            "i32 value(E v) => match v { A(n) | B(n) | D(n) => n; };")
    with server(compiler, root) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        marked = token_map(client, path.as_uri(), code)
        first = code.index("A(n)") + 2
        check(definition(client, path.as_uri(), code, first) == {
            "uri": path.as_uri(), "range": span(code, first, "n")
        }, "first payload binding")
        for use in ("B(n)", "D(n)", "=> n"):
            check_use(client, path, code, marked, use, "n", "A(n)", "aooConstant", "i32")


def requirements(compiler: Path, root: Path) -> None:
    path = root / "requirements.aoo"
    source = ("trait Measure { i32 size; i32 measure(self); i32 twice(self) => self.measure() * 2 + self.size; }\n"
              "i32 g<Measure T, type U, i32 K>(T t, U u) => t.measure() + t.size + K;\n")
    with server(compiler, root) as client:
        for version, types in enumerate(("", "A", "AB"), 1):
            code = source
            for name in types:
                code += (f"type {name} {{ public i32 size; trait Measure {{ i32 measure(self) => self.size; }} }}\n"
                         f"i32 use{name}({name} v) => g<{name}, i32, 1>(v, 0) + v.twice();\n")
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            marked = token_map(client, path.as_uri(), code)
            for receiver in ("self", "t"):
                for word, kind in (("measure", "method"), ("size", "property")):
                    check_use(client, path, code, marked, f"{receiver}.{word}", word, f"i32 {word}", kind, f"i32 Measure:{word}")
            for use, word, target, kind in (
                ("T t", "T", "Measure T", "typeParameter"),
                ("U u", "U", "type U", "typeParameter"),
                ("+ K", "K", "i32 K", "aooConstant"),
            ):
                check_use(client, path, code, marked, use, word, target, kind, target)


def incomplete_types(compiler: Path, root: Path) -> None:
    path = root / "lambda.aoo"
    code = "i32 main() { auto f = [Missing a = 1] i32 (i32 c) { return a.foo() + c; }; return f(1); }"
    callable_types = ROOT / "tests" / "types" / "callable_types.aoo"
    with server(compiler, root) as client:
        client.open(path, code)
        for word in ("Missing", "foo", "["):
            start = code.index(word)
            for offset in (start, start + len(word)):
                answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset))
                check(answer is None, f"{word}: {answer}")
        for offset in (code.index("f ="), code.index("f(1)")):
            answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset))
            check(hover_text(answer) == "(local) auto f", repr(answer))
        # Even a fully known surrounding closure type does not describe a missing name.
        updated = "i32 main() { auto f = [] i32 () { return missing; }; return f(); }"
        client.edit(path, 2, updated)
        hover(client, path.as_uri(), updated, updated.index("f ="), "f", "[]i32()")
        pos = point(updated, updated.index("missing"))
        check(client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=pos) is None, "outer closure hover")
        client.close(path)
        text = callable_types.read_text("utf-8-sig")
        client.open(callable_types, text)
        start = text.index("get()??->value + b + c")
        for offset in (start, start + len("get")):
            answer = client.request("textDocument/hover", textDocument={"uri": callable_types.as_uri()}, position=point(text, offset))
            check(answer is None, repr(answer))