"""Test definitions, hovers and decoded semantic tokens from aoo lsp."""

from __future__ import annotations

import argparse
import shutil
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import NamedTuple, cast

from test_frontend import ROOT, RunnerOptions, check
from test_lsp import Client, Message, server, units


class Token(NamedTuple):
    text: str
    kind: str
    declaration: bool


def point(text: str, offset: int) -> Message:
    prefix = text[:offset]
    return {"line": prefix.count("\n"), "character": units(prefix.rsplit("\n", 1)[-1])}


def span(text: str, offset: int, word: str) -> Message:
    return {"start": point(text, offset), "end": point(text, offset + len(word))}


def token_map(client: Client, uri: str, code: str,
              styles: dict[tuple[int, int], set[str]] | None = None) -> dict[tuple[int, int], Token]:
    provider = client.capabilities["semanticTokensProvider"]
    check(provider["full"], repr(provider))
    kinds: list[str] = provider["legend"]["tokenTypes"]
    modifiers: list[str] = provider["legend"]["tokenModifiers"]
    data: list[int] = client.request("textDocument/semanticTokens/full", textDocument={"uri": uri})["data"]
    check(len(data) % 5 == 0, repr(data))
    lines = code.splitlines()
    result: dict[tuple[int, int], Token] = {}
    line = column = end = 0
    for i in range(0, len(data), 5):
        delta, start, width, kind, flags = data[i:i + 5]
        line += delta
        column = start if delta else column + start
        check(delta >= 0 and start >= 0 and width > 0 and (delta or column >= end), repr(data[i:i + 5]))
        end = column + width
        check(0 <= kind < len(kinds) and 0 <= flags < 1 << len(modifiers), repr(data[i:i + 5]))
        check(end <= units(lines[line]), lines[line])
        text = lines[line].encode("utf-16-le")[2 * column:2 * end].decode("utf-16-le")
        if styles is not None:
            styles[line, column] = {name for bit, name in enumerate(modifiers) if flags & (1 << bit)}
        result[line, column] = Token(text, kinds[kind], bool(flags & (1 << modifiers.index("declaration"))))
    return result


def tokens(client: Client, uri: str, code: str) -> list[Token]:
    return list(token_map(client, uri, code).values())


def definition(client: Client, uri: str, code: str, offset: int) -> Message | list[Message] | None:
    return client.request("textDocument/definition", textDocument={"uri": uri}, position=point(code, offset))


def hover_text(answer: Message) -> str:
    contents = answer["contents"]
    return "\n\n".join(contents) if isinstance(contents, list) else contents["value"]


def hover(client: Client, uri: str, code: str, offset: int, word: str, signature: str) -> None:
    answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
    check(answer and answer["range"] == span(code, offset, word), f"{word}: {answer}")
    check(signature in hover_text(answer), f"{signature}: {answer}")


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


def check_use(client: Client, path: Path, code: str, marked: dict[tuple[int, int], Token],
              use: str, word: str, target: str, kind: str, signature: str) -> None:
    uri = path.as_uri()
    start = code.index(use) + use.rindex(word)
    site = code.index(target) + target.rindex(word)
    expected: Message = {"uri": uri, "range": span(code, site, word)}
    for offset, declaration in ((site, True), (start, False)):
        pos = point(code, offset)
        token = marked.get((pos["line"], pos["character"]))
        check(token == Token(word, kind, declaration), f"{use} at {pos}: {token}")
    for offset in (start, start + len(word)):
        actual = definition(client, uri, code, offset)
        check(actual == expected, f"{use} at {offset}: {actual} != {expected}")
    for offset in (start, start + len(word) - 1):
        answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
        check(answer and answer["range"] == span(code, start, word), f"{use} at {offset}: {answer}")
        check(signature in hover_text(answer), f"{signature}: {answer}")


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


def programs(compiler: Path, root: Path) -> None:
    path = root / "app.aoo"
    uri = path.as_uri()
    code = "import api:answer as get;\ni32 main() => get();"
    first = root / "one.aoo"
    second = root / "two.aoo"
    source = "module lib;\nexport i32 answer() => 42;"
    path.write_bytes(code.encode())
    first.write_bytes(source.encode())
    second.write_bytes(source.encode())
    (root / "api.aoo").write_bytes(b"module api; export lib:answer;")
    choices: list[Message] = [
        {"name": dep.stem, "arguments": ["--no-std", path.name, "api.aoo", dep.name]} for dep in (first, second)
    ]
    with server(compiler, root, choices) as client:
        client.open(path, code)

        def check_target(dep: Path, current: str) -> None:
            target: Message = {"uri": dep.as_uri(), "range": span(current, current.index("answer"), "answer")}
            for offset in (code.index("answer"), code.index("get"), code.rindex("get")):
                got = definition(client, uri, code, offset)
                check(got == target, f"{got} != {target}")
            hover(client, uri, code, code.rindex("get"), "get", "(alias = lib:answer) i32 get()")

        check_target(first, source)
        updated = "// 😺\r\n" + source
        client.open(first, updated)
        check_target(first, updated)
        client.edit(first, 2, source.replace("answer", "other"))
        check(definition(client, uri, code, code.rindex("get")) is None, "stale dependency")
        check(not any(t.text == "get" for t in tokens(client, uri, code)), "stale alias")
        client.close(first)
        check_target(first, source)
        client.request("aoo/selectProgram", uri=uri, name="two")
        check_target(second, source)
        second.write_bytes(updated.encode())
        client.send("workspace/didChangeWatchedFiles", {"changes": [{"uri": second.as_uri(), "type": 2}]})
        check_target(second, updated)
        literal: Message = {"name": "inline", "arguments": [path.name, "api.aoo", "--no-std", "--literal-code", source]}
        client.send("workspace/didChangeConfiguration", {"settings": {"programs": [literal]}})
        hover(client, uri, code, code.rindex("get"), "get", "(alias = lib:answer) i32 get()")
        check(definition(client, uri, code, code.rindex("get")) is None, "inline source has no file to jump to")
        check(Token("main", "function", True) in tokens(client, uri, code), "inline source replaced the open file")


def top_level_visibility(compiler: Path, root: Path) -> None:
    first, second, third = (root / name for name in ("visibility_a.aoo", "visibility_b.aoo", "visibility_c.aoo"))
    source = """module scope;
public i32 shared() => 42;
private i32 secret() => 1;
i32 local() => secret();
"""
    code = """module scope;
private i32 secret() => 2;
/// See [`module:shared`].
i32 forward() { return module:shared() + secret(); }
"""
    unopened = "module scope; import scope:shared as get; i32 forward() => module:shared() + get();"
    files = {first: source, second: code, third: unopened}
    for path, content in files.items():
        path.write_text(content, encoding="utf-8")
    program: Message = {"name": "scope", "arguments": [*(str(path) for path in files), "--no-std"]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(first, source)
        client.open(second, code)
        uri = second.as_uri()
        doc = {"uri": uri}
        shared = code.index("shared()")
        secret = code.rindex("secret")
        declare_shared = {"uri": first.as_uri(), "range": span(source, source.index("shared"), "shared")}
        declare_secret = {"uri": uri, "range": span(code, code.index("secret"), "secret")}
        check(client.capabilities["referencesProvider"], repr(client.capabilities))
        check(definition(client, uri, code, shared) == declare_shared, "module:shared did not resolve across files")
        check(definition(client, uri, code, secret) == declare_secret, "a private function from another file was chosen")
        hover(client, uri, code, code.rindex("module:"), "module", "module scope")
        hover(client, uri, code, code.index("forward"), "forward", f"[`module:shared`]({first.as_uri()}#L2)")
        hover(client, uri, code, shared, "shared", "public i32 shared()")
        hover(client, uri, code, secret, "secret", "private i32 secret()")
        hover(client, uri, code, code.index("private"), "private", "private")
        semantic = token_map(client, uri, code)
        for word in ("module:", "private"):
            pos = point(code, code.rindex(word))
            check(semantic[pos["line"], pos["character"]] == Token(word.rstrip(":"), "keyword", False), repr(semantic))
        shared_uses = [{"uri": uri, "range": span(code, shared, "shared")}]
        for snippet, word in (("shared as", "shared"), ("get;", "get"), ("shared()", "shared"), ("get()", "get")):
            shared_uses.append({"uri": third.as_uri(), "range": span(unopened, unopened.index(snippet), word)})
        secret_use = {"uri": uri, "range": span(code, secret, "secret")}
        for include in (False, True):
            for position, uses, decl in ((shared, shared_uses, declare_shared), (secret, [secret_use], declare_secret)):
                result = client.request("textDocument/references", textDocument=doc, position=point(code, position),
                                        context={"includeDeclaration": include})
                expected = [*uses, decl] if include else uses
                check(len(result) == len(expected) and all(location in result for location in expected), repr((result, expected)))
        client.open(third, unopened)
        reopened = client.request("textDocument/references", textDocument=doc, position=point(code, shared),
                                  context={"includeDeclaration": False})
        check(len(reopened) == len(shared_uses) and all(location in reopened for location in shared_uses), repr(reopened))
        for position, uses in ((shared, [shared_uses[0]]), (secret, [declare_secret, secret_use])):
            result = client.request("textDocument/documentHighlight", textDocument=doc, position=point(code, position))
            check(result == [{"range": location["range"], "kind": 1} for location in uses], repr(result))


def headers(compiler: Path, root: Path) -> None:
    path = root / "native.aoo"
    code = 'import "C":answer;\ni32 main() => answer(42);'
    path.write_bytes(code.encode())
    (root / "api.h").write_bytes(b'#include "detail.h"')
    header = root / "detail.h"
    source = "int answer(int value);"
    header.write_bytes(source.encode())
    program: Message = {"name": "C", "arguments": [path.name, "api.h", "--no-std"]}
    with server(compiler, root, [program]) as client:
        client.open(path, code)
        updated = "/// See [`not_aoo`].\r\n/* 😺 中 */ " + source
        client.open(header, updated)
        for text in (updated, source):
            expected: Message = {"uri": header.as_uri(), "range": span(text, text.index("answer"), "answer")}
            for snippet in ("answer;", "answer(42)"):
                actual = definition(client, path.as_uri(), code, code.index(snippet))
                check(actual == expected, f"{actual} != {expected}")
                exact(client, path, code, snippet, "answer", "import i32 answer(~i32 value)", plaintext=True, prototype="(C) int answer(int value)")
            if text == updated:
                check(client.request("textDocument/semanticTokens/full", textDocument={"uri": header.as_uri()}) is None, "header claimed")
                client.close(header)
        record = "/* 😺 */ typedef struct Pair { int left, right; } Pair;"
        client.open(header, record)
        code = ('import "C":Pair;\r\ni32 main() { i32 𐐀数 = 42; Pair pair {left = 0, right = 𐐀数}; '
                'return pair.right; }')
        client.edit(path, 2, code)
        items = tokens(client, path.as_uri(), code)
        check(Token("𐐀数", "aooConstant", True) in items and Token("𐐀数", "aooConstant", False) in items, repr(items))
        for field in ("left", "right"):
            actual = definition(client, path.as_uri(), code, code.rindex(field))
            check(actual == {"uri": header.as_uri(), "range": span(record, record.index(field), field)}, repr(actual))


MARKDOWN: Message = {"textDocument": {"hover": {"contentFormat": ["plaintext", "markdown"]}}}


def exact(client: Client, path: Path, code: str, snippet: str, word: str, declaration: str | tuple[str, str],
          documentation: str = "", *, plaintext: bool = False, prototype: str = "", expression: str = "",
          within: int | None = None, caret: int = 0) -> None:
    offset = code.index(snippet) + (snippet.index(word) if within is None else within)
    answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset + caret))
    signature, details = (declaration, "") if isinstance(declaration, str) else declaration
    fence = chr(96) * 3
    blocks = [(value, language) for value, language in
              ((expression, "aoo"), (signature, "aoo"), (prototype, "c"), (details, "aoo"), (documentation, ""))
              if value]
    if plaintext:
        expected = {"kind": "plaintext", "value": "\n\n".join(value for value, _ in blocks)}
    else:
        expected = []
        for value, language in blocks:
            delimiter = fence
            while delimiter in value:
                delimiter += chr(96)
            expected.append(f"{delimiter}{language}\n{value}\n{delimiter}" if language else value)
    check(answer and answer["range"] == span(code, offset, word) and answer["contents"] == expected,
          f"{snippet} ({word}): {answer} != {expected}")


def field_defaults(compiler: Path, root: Path) -> None:
    path = root / "field_defaults.aoo"
    short = "é" * 78
    long = short + "é"
    code = r'''type Config<type T> {
    /// The default item size.
    public usize count = T:type:size, spare, steps = 0xFF;
    public u8[2] text = "a\n";
    public usize split = (1 +
        2);
    public u8[156] short = "{short}";
    public u8[158] long = "{long}";
}
void observe() {
    Config<u32> cfg = { count = 8, spare = 9, text = "xy" };
    cfg.count;
    cfg.spare;
    cfg.steps;
    cfg.text;
}
'''.replace("{short}", short).replace("{long}", long)
    headers = (
        ("count = T:type:size", "count", "usize", " = T:type:size", "The default item size."),
        ("spare, steps", "spare", "usize", "", "The default item size."),
        ("steps = 0xFF", "steps", "usize", " = 0xFF", "The default item size."),
        ('text = "a', "text", "u8[2]", r' = "a\n"', ""),
        ("split = (1", "split", "usize", " = ...", ""),
        ('short = "', "short", "u8[156]", f' = "{short}"', ""),
        ('long = "', "long", "u8[158]", " = ...", ""),
    )
    references = (("cfg.count", "count"), ("cfg.spare", "spare"), ("cfg.steps", "steps"), ("cfg.text", "text"),
                  ("count = 8", "count"), ("spare = 9", "spare"), ('text = "xy"', "text"))
    for plaintext in (False, True):
        with server(compiler, root, capabilities=None if plaintext else MARKDOWN, stdio=True) as client:
            client.open(path, code)
            check(not (issues := client.diagnostics(path)), repr(issues))
            for snippet, field, type_name, suffix, docs in headers:
                exact(client, path, code, snippet, field, f"(field) {type_name} Config<T>:{field}{suffix}", docs, plaintext=plaintext)
            for snippet, field in references:
                declaration, _, type_name, suffix, docs = next(item for item in headers if item[1] == field)
                signature = f"(field) {type_name} Config<T>:{field}{suffix}"
                content = (signature, "T = u32") if snippet.startswith("cfg.") else signature
                exact(client, path, code, snippet, field, content, docs, plaintext=plaintext)
                offset = code.index(snippet) + snippet.index(field)
                at = code.index(declaration) + declaration.index(field)
                check(definition(client, path.as_uri(), code, offset) == {"uri": path.as_uri(), "range": span(code, at, field)}, snippet)


def type_constructor_hovers(compiler: Path, root: Path) -> None:
    path = root / "type_constructor_hovers.aoo"
    code = """type Value = u8!;
type Pointed = u8!*;
type MutablePointer = u8*!;
type SliceItems = u8![];
type WholeSlice = u8[]!;
type WholeArray = u8[4]!;
type PointerSlice = u8*![];
type PointerToPointer = u8*!*;
type Both = u8!*!;
type Box<type T> {}
type Generic<type T> = Box<T>!*;
type Grouped = (/* before */ u8! /* after */)*;
type IteratorPointer = (u8~>void)*;
type Fn = u16(u8!, u32);
type Closure = [u32[2], u8*]u16(u8!*, (u8~>void)*);
type NullableClosure = []u8(u16)?;
type NullablePointer = u8*?;
type GroupOnly = (u8);
bool compareSlice<type T>() => T == u8![];
bool compareValue<type T>() => T == u8!;
void take<type T>() {}
void typeSites<type T>() {
    bool same = T == u8[4] || T == u8(u8);
    take<u8[3]>();
    take<u8(u8)>();
    take<u8[4]!>();
    take<T[3]!>();
    take<u8[2][3]>();
    take<T[3]*>();
    take<u8(~u16)>();
}
void consume<type... Ts>(Ts... args) { Ts[0] first = dup args[0]; }
void identifier(u8 n) {}
void real(u8! x) {
    x!;
    identifier(1u8);
    u8[auto] inferred = [1, 2, 3];
    auto actual = inferred[1];
    consume(1u8);
}
"""
    for plaintext in (False, True):
        def quoted(type_name: str) -> str:
            return type_name if plaintext else f"`{type_name}`"

        mutable = (
            ("Value = u8!", "u8!", "the value", "u8", 0),
            ("Pointed = u8!*", "u8!*", "the pointed-to value", "u8", 0),
            ("MutablePointer = u8*!", "u8*!", "the pointer itself", "u8*", 0),
            ("SliceItems = u8![]", "u8![]", "the elements of the slice", "u8", 0),
            ("WholeSlice = u8[]!", "u8[]!", "the slice itself", "u8[]", 0),
            ("WholeArray = u8[4]!", "u8[4]!", "the array", "u8[4]", 0),
            ("PointerSlice = u8*![]", "u8*![]", "the elements of the slice", "u8*", 0),
            ("PointerToPointer = u8*!*", "u8*!*", "the pointed-to value", "u8*", 0),
            ("Both = u8!*!", "u8!*!", "the pointed-to value", "u8", 0),
            ("Both = u8!*!", "u8!*!", "the pointer itself", "u8!*", 1),
            ("Generic<type T> = Box<T>!*", "Box<T>!*", "the pointed-to value", "Box<T>", 0),
            ("Grouped = (/* before */ u8! /* after */)*", "(/* before */ u8! /* after */)*", "the pointed-to value", "u8", 0),
            ("u16(u8!, u32)", "u8!", "the value", "u8", 0),
            ("u16(u8!*, (u8~>void)*)", "u8!*", "the pointed-to value", "u8", 0),
            ("compareSlice<type T>() => T == u8![]", "u8![]", "the elements of the slice", "u8", 0),
            ("compareValue<type T>() => T == u8!", "u8!", "the value", "u8", 0),
            ("take<u8[4]!>", "u8[4]!", "the array", "u8[4]", 0),
            ("take<T[3]!>", "T[3]!", "the array", "T[3]", 0),
        )
        closure = "[u32[2], u8*]u16(u8!*, (u8~>void)*)"
        constructors = (
            ("Pointed = u8!*", "*", "u8!*", f"Pointer to {quoted('u8!')}.", 0),
            ("IteratorPointer = (u8~>void)*", "*", "(u8~>void)*", f"Pointer to {quoted('(u8~>void)')}.", 0),
            ("IteratorPointer = (u8~>void)*", "~>", "u8~>void", f"Yield type {quoted('u8')}, return type {quoted('void')}.", 0),
            ("NullableClosure = []u8(u16)?", "?", "[]u8(u16)?", f"Makes the closure without captures nullable: {quoted('[]u8(u16)')}.", 0),
            ("NullablePointer = u8*?", "?", "u8*?", f"Makes the pointer nullable: {quoted('u8*')}.", 0),
            *(("WholeArray = u8[4]!", word, "u8[4]", f"Array of {quoted('u8')} elements with length {quoted('4')}.", 0) for word in "[]"),
            *(("u8[auto] inferred", word, "u8[auto]", f"Array of {quoted('u8')} elements with length inferred from context.", 0) for word in "[]"),
            *(("SliceItems = u8![]", word, "u8![]", f"Slice of {quoted('u8!')} elements.", 0) for word in "[]"),
            *(("Fn = u16(u8!, u32)", word, "u16(u8!, u32)", "Parameter list of the function type.", 0) for word in "()"),
            (closure, "[", closure, "Capture list of the closure type.", 0),
            (closure, "]", closure, "Capture list of the closure type.", 1),
            (closure, "(", closure, "Parameter list of the closure type.", 0),
            (closure, ")", closure, "Parameter list of the closure type.", 1),
            *((closure, word, "u32[2]", f"Array of {quoted('u32')} elements with length {quoted('2')}.", 1 if word == "[" else 0) for word in "[]"),
            *(("T == u8[4]", word, "u8[4]", f"Array of {quoted('u8')} elements with length {quoted('4')}.", 0) for word in "[]"),
            *(("take<u8[3]>", word, "u8[3]", f"Array of {quoted('u8')} elements with length {quoted('3')}.", 0) for word in "[]"),
            *(("take<u8[2][3]>", word, "u8[2]", f"Array of {quoted('u8')} elements with length {quoted('2')}.", 0) for word in "[]"),
            *(("take<u8[2][3]>", word, "u8[2][3]", f"Array of {quoted('u8[2]')} elements with length {quoted('3')}.", 1) for word in "[]"),
            *(("take<T[3]*>", word, "T[3]", f"Array of {quoted('T')} elements with length {quoted('3')}.", 0) for word in "[]"),
            *(("T == u8(u8)", word, "u8(u8)", "Parameter list of the function type.", 0) for word in "()"),
            *(("take<u8(u8)>", word, "u8(u8)", "Parameter list of the function type.", 0) for word in "()"),
            *(("take<u8(~u16)>", word, "u8(~u16)", "Parameter list of the function type.", 0) for word in "()"),
        )
        with server(compiler, root, capabilities=None if plaintext else MARKDOWN, stdio=True) as client:
            client.open(path, code)
            check(not (issues := client.diagnostics(path)), repr(issues))
            uri = path.as_uri()
            for snippet, shape, subject, part, nth in mutable:
                at = [m for m, letter in enumerate(snippet) if letter == "!"][nth]
                exact(client, path, code, snippet, "!", shape, f"Makes {subject} mutable: {quoted(part)}.", plaintext=plaintext, within=at)
            for snippet, word, shape, docs, nth in constructors:
                at = [m for m in range(len(snippet)) if snippet.startswith(word, m)][nth]
                for caret in range(len(word)):
                    exact(client, path, code, snippet, word, shape, docs, plaintext=plaintext, within=at, caret=caret)
            exact(client, path, code, "u8[auto] inferred", "auto", "auto = 3", plaintext=plaintext)
            exact(client, path, code, "identifier(1u8)", "1u8", "(literal) u8 = 1", plaintext=plaintext)
            exact(client, path, code, "inferred[1]", "[", "u8* u8[auto]:op[](self, usize index)", "Built-in operator.", plaintext=plaintext)
            for snippet, words in (("GroupOnly = (u8)", "()"), ("Ts[0] first", "[]"), ("identifier(u8 n)", "()"),
                                   ("identifier(1u8)", "()"), ("u16(u8!, u32)", ","), ("Box<T>!*", "<>"), ("x!;", "!")):
                for word in words:
                    at = code.index(snippet) + snippet.index(word)
                    answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
                    check(answer is None, repr((snippet, word, answer)))
            styles: dict[tuple[int, int], set[str]] = {}
            token_map(client, uri, code, styles)
            for snippet, word, expected in (("x!;", "x", True), ("T == u8![]", "u8", False)):
                pos = point(code, code.index(snippet) + snippet.index(word))
                check(("aooModification" in styles[pos["line"], pos["character"]]) == expected, repr(pos))
            partial = code + "type Draft = u8["
            client.edit(path, 2, partial)
            check(bool(client.diagnostics(path, 2)), "missing incomplete type diagnostic")
            answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(partial, len(partial) - 1))
            check(answer is None or answer["range"] == span(partial, len(partial) - 1, "["), repr(answer))
            fixed = partial + "4];"
            client.edit(path, 3, fixed)
            check(not (issues := client.diagnostics(path, 3)), repr(issues))
            exact(client, path, fixed, "Draft = u8[4]", "]", "u8[4]", f"Array of {quoted('u8')} elements with length {quoted('4')}.", plaintext=plaintext)


def builtin_types(compiler: Path, root: Path) -> None:
    path = root / "builtin_types.aoo"
    unsigned = (
        (8, "255"), (16, "65,535"), (32, "4,294,967,295"), (64, "18,446,744,073,709,551,615"),
    )
    signed = (
        (8, "-128", "127"), (16, "-32,768", "32,767"), (32, "-2,147,483,648", "2,147,483,647"),
        (64, "-9,223,372,036,854,775,808", "9,223,372,036,854,775,807"),
    )
    # This driver runs against x86_64-windows-msvc, the currently supported target.
    descriptions = {
        **{f"u{bits}": f"An unsigned {bits}-bit integer ranging from 0 to {end}." for bits, end in unsigned},
        **{f"i{bits}": f"A signed {bits}-bit integer ranging from {first} to {last}." for bits, first, last in signed},
        "usize": "An unsigned, pointer-sized integer used for sizes, lengths and indexes. 64 bits on the current target.",
        "isize": "A signed, pointer-sized integer used for sizes, lengths and indexes. 64 bits on the current target.",
        "f32": "A 32-bit IEEE 754 single-precision floating-point number.",
        "f64": "A 64-bit IEEE 754 double-precision floating-point number.",
        "bool": "A 1-byte Boolean type with the values `true` and `false`.",
        "void": "A 0-byte type with no values.",
    }
    code = "\n".join(f"type Alias_{name} = {name};" for name in descriptions) + """
type Cell<type T> { public T value; }
type UIntCell = Cell<u32>;
type VoidCell = Cell<void>;
usize size() => u32:type:size;
bool same() => u32 == u32;
^ halt() { for {} }
type Callback = []^();
type Derives { dup = auto; public u8 value; }
u32 xor(u32 x, u32 y) => x ^ y;
void sample(Alias_u32 n) {
    auto answer = n;
    i32*? nope = void;
    bool yes = true;
    bool no = false;
    u8[auto] bytes = [1, 2];
}
void unresolved() { auto unknown = missing; }
"""
    for plaintext in (False, True):
        with server(compiler, root, capabilities=None if plaintext else MARKDOWN) as client:
            client.open(path, code)
            issues = client.diagnostics(path)
            check({item["code"] for item in issues} == {"type.unknown-name"}, repr(issues))
            for name, docs in descriptions.items():
                exact(client, path, code, f"= {name};", name, name, docs, plaintext=plaintext)
            for snippet, name in (("Cell<u32>", "u32"), ("Cell<void>", "void"), ("u32:type:size", "u32"),
                                  ("u32 ==", "u32"), ("== u32", "u32")):
                exact(client, path, code, snippet, name, name, descriptions[name], plaintext=plaintext)
            for snippet in ("^ halt", "[]^()"):
                exact(client, path, code, snippet, "^", "^",
                      "The ear of a manul that has gone into hiding and will not come back. A function with this return type never returns.",
                      plaintext=plaintext)
            for snippet, word, signature, docs in (
                ("auto answer", "auto", "auto = Alias_u32", ""),
                ("auto unknown", "auto", "auto", "The type is inferred from context."),
                ("[auto]", "auto", "auto = 2", ""),
                ("nope = void", "void", "(literal) i32*? = void", "The null value of a nullable pointer. It points to no object."),
                ("yes = true", "true", "(literal) bool = true", ""),
                ("no = false", "false", "(literal) bool = false", ""),
                ("x ^ y", "^", "u32 u32:op^(self, u32 other)", "Built-in operator."),
            ):
                exact(client, path, code, snippet, word, signature, docs, plaintext=plaintext)
            hover(client, path.as_uri(), code, code.index("Alias_u32 n"), "Alias_u32", "type Alias_u32 = u32")
            exact(client, path, code, "dup = auto", "auto", "dup = auto",
                  "Allows implicit duplication of this type.", plaintext=plaintext)


def keyword_roles(compiler: Path, root: Path) -> None:
    path = root / "roles.aoo"
    code = """type Disabled { dup = void; }
type Pair [
    public u8 a = 1;
    public u8 b = 2;
]
bool isVoid<type T>() => T == void;
void config<u8 N := 1>(u8 value := N) {}
void pack(u8... xs := 1; 2) {}
void inspect(~i64 fe, i64 size) { i64 arg = fe + size; }
void sample(~i64 fe, i64 size) {
    i32*? p = void;
    bool empty = p == void;
    []i32()? f = void;
    bool none = f == void;
    Pair x = [auto, 2];
    Pair y = [auto; 2];
    auto [a, void] = x;
    config<auto>(auto);
    config<N := auto>(value := auto);
    pack(xs := auto);
    isVoid<u8>();
    inspect(fe := fe, size := size);
}"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        styles: dict[tuple[int, int], set[str]] = {}
        marked = token_map(client, path.as_uri(), code, styles)

        def role(snippet: str, word: str, kind: str, signature: str, docs: str = "") -> None:
            pos = point(code, code.index(snippet) + snippet.index(word))
            site = pos["line"], pos["character"]
            check(site in marked and marked[site].kind == kind, f"{snippet}: {marked.get(site)}")
            exact(client, path, code, snippet, word, signature, docs)

        role("dup = void", "void", "keyword", "dup = void", "Disables duplication of this type.")
        role("T == void", "void", "type", "void", "A 0-byte type with no values.")
        for snippet in ("i32*? p = void", "p == void"):
            role(snippet, "void", "aooLiteral", "(literal) i32*? = void",
                 "The null value of a nullable pointer. It points to no object.")
        for snippet in ("f = void", "f == void"):
            role(snippet, "void", "aooLiteral", "(literal) []i32()? = void",
                 "The null value of a nullable closure. No function is bound.")
        role("[a, void]", "void", "keyword", "(skip) void", "Skips this field or element without binding, moving or duplicating it.")
        for snippet in ("[auto, 2]", "[auto; 2]"):
            role(snippet, "auto", "aooLiteral", "(default) auto", "Uses the default value of each corresponding field.")
        for snippet in ("<auto>", "(auto)", "N := auto", "value := auto", "xs := auto"):
            role(snippet, "auto", "aooLiteral", "(default) auto",
                 "Uses the default value of this parameter. A parameter pack uses all its defaults.")
        for snippet, word, expected in (
            ("~i64 fe", "fe", "(local) ~i64 fe"),
            ("fe +", "fe", "(local) ~i64 fe"),
            ("fe :=", "fe", "(parameter) ~i64 fe"),
            (":= fe,", "fe", "(local) ~i64 fe"),
            ("i64 size", "size", "(view) i64 size"),
            ("+ size", "size", "(view) i64 size"),
            ("size :=", "size", "(parameter) i64 size"),
            (":= size)", "size", "(view) i64 size"),
        ):
            role(snippet, word, "aooConstant", expected)
            pos = point(code, code.index(snippet) + snippet.index(word))
            modifiers = styles[pos["line"], pos["character"]]
            check(("aooView" in modifiers) == (word == "size"), f"{snippet}: {modifiers}")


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
            exact(client, path, code, snippet, "Polygon", "export type Polygon", polygon)
        for name in ("x", "y"):
            exact(client, path, code, name + " = 0", name, f"(field) f64 Polygon:{name} = 0", "The position of the center.")
        exact(client, path, code, "area(self)", "area", "f64 Polygon:area(self)",
              "This line is part of the text.\nThis line is part of the same text.")
        exact(client, path, code, "clear(self!)", "clear", "void Polygon:clear(self!)")
        exact(client, path, code, "show(self)", "show", "void Polygon:show(self)")
        exact(client, path, code, "tag = 0", "tag", "(field) u64 Polygon:tag = 0")
        exact(client, path, code, "~self", "self", "(local) ~Polygon self", "Destroys the shape.")
        exact(client, path, code, "enum Axis", "Axis", "enum Axis", "See `Missing:name`.")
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
              "A value.\n\n```aoo\nauto v = 1i32;\n// [`ExampleOnly`]\n```")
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
            "type N { i32 y; ~self! { self.y = 0; } }")
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        for snippet in ("~self {", "self.x"):
            exact(client, path, code, snippet, "self", "(local) ~M self")
        for snippet in ("~self!", "self.y"):
            exact(client, path, code, snippet, "self", "(local) ~N! self")


def documentation_program(compiler: Path, root: Path) -> None:
    a, b, api, app = (root / name for name in ("z #库.aoo", "a.aoo", "docs_api.aoo", "docs_app.aoo"))
    peer = root / "api_peer.aoo"
    relay = root / "relay.aoo"
    files = {
        peer: "module api; import geo:Point; Point copy() => module:create();",
        relay: "module relay; export api:*; import geo:Point; Point copy() => create();",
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
            (api, "geo:create", "create", "export Point geo:create()"),
            (app, "api:create", "create", "import Point geo:create()"),
            (app, "as build", "build", "(alias = geo:create) Point build()"),
            (app, "build()", "build", "(alias = geo:create) Point build()"),
        ):
            exact(client, path, files[path], snippet, word, signature,
                  f"Returns [`Point`]({a.as_uri()}#L4).")
        for path in (peer, relay):
            exact(client, path, files[path], "create()", "create", "export Point geo:create()",
                  f"Returns [`Point`]({a.as_uri()}#L4).")
        for path in (a, b):
            exact(client, path, files[path], "module geo", "geo", "module geo", "First module.\n\nSecond module.")
        exact(client, app, files[app], "as g", "g", "(alias = geo) module g", "First module.\n\nSecond module.")
        exact(client, app, files[app], "Point p", "Point", "import type geo:Point",
              f"First block. See [`Point:x`]({a.as_uri()}#L4).\n\nSecond block.")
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
            exact(client, path, code, snippet, word, signature)
        exact(client, path, code, "i32 count", "count", "(field) i32 Read:count", "A required field.")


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
    for auto n in b { n; }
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
                check(answer == first and answer["range"] == span(code, at, name), repr((name, delta, answer)))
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
                    def actual(signature):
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
    u32 count;
    u32![] storage;
    public void push(self!, ~u32 step) { self.count++; self.storage[0] := step; }
    public u32 get(self) => self.count;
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


def expression_hovers(compiler: Path, root: Path) -> None:
    path = root / "values.aoo"
    source = """void sample<type T, usize N := 2>(T![] items, void*? raw, T..=T r, T val) {
    T!*? ptr = raw as T!*?;
    T!* dst = ptr??;
    usize size = items.len();
    auto p = items.ptr();
    auto field = r.start;
    auto st = r.end;
    auto slice = items[..];
    auto tail = items[1..];
    auto part = items[..=2];
    auto bounds = val..=val;
    T a = 5;
    auto b = 6 as T;
    auto tmp = val;
    auto x = tmp as u64;
    i32 k = -5;
    u64 big = 1 << 40;
    u8[] path = "abc";
    u16[] smile = "😀";
    auto name = c"abc";
    auto ch = 'a';
    auto yes = true;
    i32*? nope = void;
    f32 ratio = 7 / 2;
    f32 rounded = 16777217f32;
    0x7F;
    auto nn = 1 < 2;
    if yes { pair(1, 2); } else { pair(3, 4); }
}
void pair(u8 a, u8 b) {}
void other(usize..usize range, i32*? address) {
    auto n = range.start;
    auto data = address??;
    u32[3] numbers = [1, 2, 3];
    auto slice = numbers[..];
    auto inclusive = 1..=5;
    auto half = 0..10;
}
"""
    calls = ("void one(u8![] a) { sample<u8>(a, void, 1..=3, 2); }\n",
             "void two(u32![] b) { sample<u32>(b, void, 1..=3, 2); }\n")
    inferred = "Type inferred from context."
    exclusive = "Includes start, excludes end."
    inclusive = "Includes start and end."
    builtin = "Built-in operator."
    with server(compiler, root, capabilities=MARKDOWN) as client:
        for version in (1, 2, 3):
            code = source + "".join(calls[:version - 1])
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            discarded = "pair(3, 4);"
            check(len(issues) == 1 and issues[0]["code"] == "flow.unreachable" and issues[0]["severity"] == 2
                  and issues[0]["tags"] == [1] and issues[0]["message"] == "Unreachable code. The condition is always true."
                  and issues[0]["range"] == span(code, code.index(discarded), discarded), repr(issues))
            exact(client, path, code, "raw as", "as", "void*?:op T!*?(~self)", builtin, expression="void*? as T!*?")
            exact(client, path, code, "ptr??", "??", "T!*?:op T!*(~self)", builtin, expression="T!*? as T!*")
            exact(client, path, code, "address??", "??", "i32*?:op i32*(~self)", builtin, expression="i32*? as i32*")
            for snippet, word, declaration, docs in (
                ("items.len", "len", "usize T![]:len(self)", "Built-in method."),
                ("items.ptr", "ptr", "T!* T![]:ptr(self)", "Built-in method."),
                ("r.start", "start", "(field) T T..=T:start", "Built-in field."),
                ("r.end", "end", "(field) T T..=T:end", "Built-in field."),
                ("T..=T", "..=", "T..=T", inclusive),
                ("val..=val", "..=", "T..=T", inclusive),
                ("T a = 5", "5", "(literal) T = 5", inferred),
                ("6 as T", "6", "(literal) T = 6", inferred),
                ("6 as T", "as", "(literal) T = 6", inferred),
            ):
                exact(client, path, code, snippet, word, declaration, docs)
            for snippet, word, declaration, docs in (
                ("items[..]", "..", "usize..usize", exclusive + "\n\nstart = 0\n\nend = items.len()"),
                ("items[1..]", "..", "usize..usize", exclusive + "\n\nend = items.len()"),
                ("items[..=2]", "..=", "usize..=usize", inclusive + "\n\nstart = 0"),
                ("numbers[..]", "..", "usize..usize", exclusive + "\n\nstart = 0\n\nend = 3"),
                ("usize..usize", "..", "usize..usize", exclusive),
                ("1..=5", "..=", "u8..=u8", inclusive),
                ("0..10", "..", "u8..u8", exclusive),
                ("range.start", "start", "(field) usize usize..usize:start", "Built-in field."),
                ('"abc"', '"abc"', "(literal) u8[]", "Type inferred from context, otherwise `u8[3]`.\nLength: 3"),
                ('"😀"', '"😀"', "(literal) u16[]", "Type inferred from context, otherwise `u8[4]`.\nLength: 2"),
                ('c"abc"', 'c"abc"', "(literal) u8*", "Length: 3 (excluding the terminating zero)."),
                ("'a'", "'a'", "(literal) u8 = 97", ""),
                ("true", "true", "(literal) bool = true", ""),
                ("nope = void", "void", "(literal) i32*? = void", "The null value of a nullable pointer. It points to no object."),
                ("0x7F", "0x7F", "(literal) u8 = 127", "Smallest integer type that holds the value."),
                ("16777217f32", "16777217f32", "(literal) f32 = 16777216", ""),
            ):
                exact(client, path, code, snippet, word, declaration, docs)
            for expr, value in (("-5", "i32 = -5"), ("1 << 40", "u64 = 1099511627776"),
                                ("7 / 2", "f32 = 3.5"), ("1 < 2", "bool = true")):
                start = code.index(expr)
                exact(client, path, code, expr, expr, "(literal) " + value, "" if expr == "1 < 2" else inferred)
                for offset in range(start + 1, start + len(expr)):
                    answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset))
                    check(answer and answer["range"] == span(code, start, expr) and value in hover_text(answer), repr(answer))
            for snippet, word in (("pair(1, 2)", "("), ("pair(1, 2)", ","), ("pair(1, 2)", ")"), ("else {", "else"),
                                  ("items.len()", "."), ("true;", ";")):
                offset = code.index(snippet) + snippet.index(word)
                answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset))
                check(answer is None, f"{snippet}: {answer}")
            if version == 1:
                exact(client, path, code, "tmp as u64", "as", "", expression="T as u64")
            else:
                types = ("u8",) if version == 2 else ("u32", "u8")
                cases = "\n\n".join(f"if (T = {kind})\n{kind} as u64\n{kind}:op u64(~self)" for kind in types)
                exact(client, path, code, "tmp as u64", "as", cases, builtin)


def literal_ranges(compiler: Path, root: Path) -> None:
    path = root / "ranges.aoo"
    source = """void sample<type T>(u64 k) {
    u8 a = match k { 1..5 => 1; else => 0; };
    u8 b = match k { 1..=5 => 1; else => 0; };
    for usize i in 0..3 {}
    for usize j in 0..=3 {}
    for 0..7 {}
    for 0..=7 {}
}
"""
    versions = (
        source.replace("<type T>", ""),
        source,
        source + "void check() { sample<u8>(0); }\n",
        source.replace("u64 k", "T k") + "void check() { sample<u16>(0); sample<u64>(0); }\n",
    )
    inferred = "Type inferred from context."
    smallest = "Smallest integer type that holds the value."
    with server(compiler, root, capabilities=MARKDOWN) as client:
        for version, code in enumerate(versions, 1):
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for op, docs in (("..", "Includes start, excludes end."), ("..=", "Includes start and end.")):
                for first, last, name in (("1", "5", "u64"), ("0", "3", "usize"), ("0", "7", "u8")):
                    snippet = first + op + last
                    if version == 4 and name == "u64":
                        exact(client, path, code, snippet, op, "T" + op + "T", docs)
                        for word in (first, last):
                            exact(client, path, code, snippet, word, "(literal) T = " + word, inferred)
                    else:
                        exact(client, path, code, snippet, op, name + op + name, docs)
                        for word in (first, last):
                            exact(client, path, code, snippet, word, f"(literal) {name} = {word}",
                                  smallest if name == "u8" else inferred)


def receiver_hovers(compiler: Path, root: Path) -> None:
    path = root / "receivers.aoo"
    code = """type Buf<type T, usize N> {
    public T![] data;
    public T* head;
    public T*? maybe;
    public T value;
    public T[N] array;
    public void inside(self) {
        usize size = self.data.len();
        void* addr = self.head as void*;
        u16 value = self.value as u16;
        auto ptr = self.maybe??;
        auto slice = self.array[..];
        auto range = self.value..self.value;
    }
}
type Span<type T> {
    public T..T bounds;
    public T last(self) => self.bounds.end;
}
void outside(Buf<u8, 4> b, Span<u8> r) {
    usize n = b.data.len();
    void* p = b.head as void*;
    u16 v = b.value as u16;
    auto q = b.maybe??;
    auto view = b.array[..];
    auto range = b.value..b.value;
    auto last = r.bounds.end;
}
void cross<type T, usize M>(Buf<T*, M> other, T x, Buf<N := M, T := u32> fixed, Span<u32> s) {
    usize n = other.data.len();
    void* p = other.head as void*;
    u16 v = fixed.value as u16;
    auto q = other.maybe??;
    auto view = other.array[..];
    auto range = fixed.value..fixed.value;
    auto last = s.bounds.end;
}
void inferred<type T, usize N>(Buf<T, N> original) {
    auto copy = dup original;
    usize length = copy.data.len();
    auto view = copy.array[..];
}
void first(Buf<u8, 4> a) { inferred<u8, 4>(a); }
void second(Buf<u16, 8> b) { inferred<u16, 8>(b); }
void noInstances<type T>(~Buf<T, 3> original, Buf<u8[], 1> container) {
    auto inferredValue = original;
    auto a = inferredValue.data.len();
    auto b = container.value.len();
}
"""
    exclusive = "Includes start, excludes end."
    sliced = exclusive + "\n\nstart = 0\n\n"
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        for base, element, length in (("self", "T", "N"), ("b", "u8", "4"), ("other", "T*", "M")):
            exact(client, path, code, base + ".data.len", "len", f"usize {element}![]:len(self)", "Built-in method.")
            exact(client, path, code, base + ".head as void*", "as",
                  f"{element}*:op void*(~self)", "Built-in operator.", expression=f"{element}* as void*")
            exact(client, path, code, base + ".maybe??", "??",
                  f"{element}*?:op {element}*(~self)", "Built-in operator.", expression=f"{element}*? as {element}*")
            exact(client, path, code, base + ".array[..]", "..", "usize..usize", sliced + "end = " + length)
        exact(client, path, code, "b.value as u16", "as", "u8:op u16(~self)", "Built-in operator.", expression="u8 as u16")
        exact(client, path, code, "self.value as u16", "as", "T as u16")
        exact(client, path, code, "fixed.value as u16", "as", "u32 as u16")
        for base, span_name, element in (("self", "self", "T"), ("b", "r", "u8"), ("fixed", "s", "u32")):
            exact(client, path, code, f"{base}.value..{base}.value", "..", f"{element}..{element}", exclusive)
            exact(client, path, code, span_name + ".bounds.end", "end",
                  f"(field) {element} {element}..{element}:end", "Built-in field.")
        exact(client, path, code, "copy.data.len", "len",
              "usize T![]:len(self)", "Built-in method.")
        exact(client, path, code, "copy.array[..]", "..", "usize..usize",
              sliced + "end = N")

        # Substituting the receiver can expose a slice or leave its type
        # unknown. Neither changes the semantic tokens of the declaration.
        exact(client, path, code, "container.value.len", "len", "usize u8[]:len(self)", "Built-in method.")
        marks = token_map(client, path.as_uri(), code)
        for snippet, expected in (("inferredValue.data.len", Token("len", "method", False)), ("container.value.len", None)):
            pos = point(code, code.index(snippet) + snippet.index("len"))
            check(marks.get((pos["line"], pos["character"])) == expected, snippet)


def literal_contexts(compiler: Path, root: Path) -> None:
    inferred = "Type inferred from context."
    with server(compiler, ROOT, capabilities=MARKDOWN) as client:
        for name, cases in (
            ("array.aoo", (("self.reserve(1)", "1"), ("self.count == 0", "0"), ("self.storage[i - 1]", "1"))),
            ("string.aoo", (("0..text.len()", "0"),)),
        ):
            path = ROOT / "std/container" / name
            code = path.read_text("utf-8")
            client.open(path, code)
            issues = client.diagnostics(path)
            check(not issues, repr(issues))
            for snippet, word in cases:
                exact(client, path, code, snippet, word, "(literal) usize = " + word, inferred)

    path = root / "literals.aoo"
    code = """void local<type T>(i32[] arr, T value, u8* raw, usize count) {
    auto index = arr[0];
    i32[3] q = [7, 8, 9];
    auto bound = 0..arr.len();
    auto span = arr[1..2];
    auto cmp = 2 == count;
    auto minus = count - 1;
    auto ptr = raw + 1;
    i32[2][2] matrix = [[1, 2], [3, 4]];
    explicitArg<i32>(7);
    take(3, 4);
    take(b := 5, a := 6);
}
void explicitArg<type U>(U input) {}
void take(u32 a, i16 b) {}
void unknown<type F>(F fn) { fn(1); }
"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        for version in (1, 2):
            if version == 2:
                code += "void checked(i32[] items, u8* p) { local<u8>(items, 0, p, 3); }\n"
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for snippet, words, name in (
                ("arr[0]", "0", "usize"), ("[7, 8, 9]", "789", "i32"), ("0..arr.len()", "0", "usize"),
                ("[[1, 2], [3, 4]]", "1234", "i32"), ("explicitArg<i32>(7)", "7", "i32"),
                ("arr[1..2]", "12", "usize"), ("2 == count", "2", "usize"), ("count - 1", "1", "usize"),
                ("take(3, 4)", "3", "u32"), ("take(3, 4)", "4", "i16"), ("b := 5", "5", "i16"), ("a := 6", "6", "u32"),
            ):
                for word in words:
                    exact(client, path, code, snippet, word, f"(literal) {name} = {word}", inferred)
            exact(client, path, code, "fn(1)", "1", "(literal) 1")
            exact(client, path, code, "raw + 1", "1", "(literal) u8 = 1", "Smallest integer type that holds the value.")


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


def comptime_mutability(compiler: Path, root: Path) -> None:
    path = root / "comptime_mutability.aoo"
    source = (ROOT / "tools" / "run" / path.name).read_text(encoding="utf-8")
    with server(compiler, root) as client:
        client.open(path, source)
        diagnostics = client.diagnostics(path)
        discarded = "return 16;"
        check(len(diagnostics) == 1 and diagnostics[0]["code"] == "flow.unreachable" and diagnostics[0]["severity"] == 2
              and diagnostics[0]["tags"] == [1] and diagnostics[0]["message"] == "Unreachable code. The condition is always false."
              and diagnostics[0]["range"] == span(source, source.index(discarded), discarded), repr(diagnostics))
        marked = token_map(client, path.as_uri(), source)
        for use, word, target, signature in (
            ("=> value;", "value", "T value)", "(view) T value"),
            ("~T value) => value;", "value", "~T value)", "(local) ~T value"),
            ("sum + saved", "saved", "T saved =", "(local) T saved"),
            ("+ inferred;", "inferred", "auto inferred =", "(local) auto inferred"),
            ("sum += item;", "item", "T item in", "(view) T item"),
            ("sum += index;", "index", "T index in", "(view) T index"),
            ("return payload;", "payload", "T payload =", "(local) T payload"),
            ("readInput(self, T input) => input;", "input", "readInput(self, T input)", "(view) T input"),
            ("=> captured;", "captured", "T captured =", "(capture) T captured"),
        ):
            check_use(client, path, source, marked, use, word, target, "aooConstant", signature)
        check_use(client, path, source, marked, "value = 9", "value", "T! value)", "aooMutable", "(view) T! value")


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


def string_contexts(compiler: Path, root: Path) -> None:
    path = root / "strings.aoo"
    code = """void take(u8[] text) {}
void strings<type T>() {
    take("allocation failed");
    u8[] slice = "abc";
    u16[] wide = "😀";
    u16[3] units = "abc";
    auto plain = "abc";
    u8[3] fixed = "abc";
    auto cstr = c"abc";
}
"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        for version in (1, 2):
            if version == 2:
                code += "void run() { strings<u8>(); }\n"
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for snippet, word, name, length, default in (
                ('take("allocation failed")', '"allocation failed"', "u8[]", 17, 17),
                ('slice = "abc"', '"abc"', "u8[]", 3, 3),
                ('wide = "😀"', '"😀"', "u16[]", 2, 4),
                ('units = "abc"', '"abc"', "u16[3]", 3, 3),
                ('plain = "abc"', '"abc"', "u8[3]", 3, None),
                ('fixed = "abc"', '"abc"', "u8[3]", 3, None),
            ):
                docs = f"Type inferred from context, otherwise `u8[{default}]`.\n" if default else ""
                exact(client, path, code, snippet, word, "(literal) " + name, docs + f"Length: {length}")
            exact(client, path, code, 'c"abc"', 'c"abc"', "(literal) u8*", "Length: 3 (excluding the terminating zero).")


def storage_grants(compiler: Path, root: Path) -> None:
    path = root / "grants.aoo"
    code = """void poke(u32! x) { x += 1; }
type Vec {
    public u32 count;
    public u32![] storage;
    u32!* op[]!(self!, usize index) => &self.storage[..self.count][index]!;
    u32* op[](self, usize index) => &self.storage[index];
    public void touch(self!) { poke(self.count!); self.storage[0] := 3; }
}
enum Num { Some(u32), None }
u32 granted(Num! tag) => match tag! { Some(y) => y; None => 0; };
void borrow<type T>(u32[4]! arr, Vec! v, u32![] s, u32!* p, Vec!* box, usize n, usize i) {
    u32! m = 0;
    poke(m!);
    auto a = &m!;
    poke(arr[1]!);
    poke(v[1]!);
    poke(s[1]!);
    auto b = &s[..n][i]!;
    poke(p[1]!);
    poke((*p)!);
    auto c = &box->count!;
    *p = 4;
    s[1] += 1;
    s[2]++;
    s[3]--;
    v.touch();
}
"""
    with server(compiler, root) as client:
        client.open(path, code)
        for version in (1, 2):
            if version == 2:
                code += """void run(u32[4]! arr, Vec! v, u32![] s, u32!* p, Vec!* box) {
    borrow<u8>(arr!, v!, s, p, box, 3, 1);
}
"""
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            styles: dict[tuple[int, int], set[str]] = {}
            marked = token_map(client, path.as_uri(), code, styles)
            for snippet, name, modified in (
                ("poke(m!)", "m", True), ("&m!", "m", True), ("match tag!", "tag", True),
                ("poke(self.count!)", "count", True), ("poke(arr[1]!)", "arr", True), ("poke(v[1]!)", "v", True),
                ("poke(s[1]!)", "s", False), ("&s[..n][i]!", "s", False),
                ("&self.storage[..self.count][index]!", "storage", False),
                ("p[1]!", "p", False), ("(*p)!", "p", False), ("&box->count!", "count", False),
                ("self.storage[0] :=", "storage", True), ("*p =", "p", True), ("s[1] +=", "s", True),
                ("s[2]++", "s", True), ("s[3]--", "s", True), ("v.touch", "touch", True),
            ):
                pos = point(code, code.index(snippet) + snippet.rindex(name))
                site = (pos["line"], pos["character"])
                check(marked[site].text == name and ("aooModification" in styles[site]) == modified,
                      f"{snippet}: {marked.get(site)} {styles.get(site)}")


def generic_subscripts(compiler: Path, root: Path) -> None:
    path = root / "generic_subscripts.aoo"
    uri = path.as_uri()
    base = """type Buf<type Elem> {
    Elem!* data;
public:
    Buf<Elem> make(Elem!* data) => {data = data};
    usize len(self) => 2;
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


def container_contexts(compiler: Path) -> None:
    path = ROOT / "std/container/array.aoo"
    code = path.read_text("utf-8")
    with server(compiler, ROOT, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        doc = {"uri": path.as_uri()}
        exact(client, path, code, "auto! result = Array<T>:new()", "auto", "auto = Array<T>")
        std = ROOT / "std/std.aoo"
        clone = next(i for i, line in enumerate(std.read_text("utf-8").splitlines(), 1) if "trait Clone" in line)
        exact(client, path, code, "result.append(self[..])", "append",
              "void Array<T>:append(self!, T[] items) if Clone in T || !T:type:dup_void",
              f"Copies the elements of `items`, using [`std:Clone`]({std.as_uri()}#L{clone}) in preference to `dup`.")
        exact(client, path, code, "result.append(self[..])", "[", "T[] Array<T>:op[..](self, usize..usize range)")
        for offset in range(code.index("export type Array"), len(code)):
            if code[offset].isspace():
                continue
            answer = client.request("textDocument/hover", textDocument=doc, position=point(code, offset))
            if answer and "T = u8" in hover_text(answer):
                content = hover_text(answer)
                check("Clone in T = false if (T = u8)" in content, f"{offset}: {answer}")
        exact(client, path, code, 'panic("allocation failed")', '"allocation failed"', "(literal) u8[]",
              "Type inferred from context, otherwise `u8[17]`.\nLength: 17")
        exact(client, path, code, "usize count = 0", "count", "(field) usize Array<T>:count = 0")
        exact(client, path, code, "self.count", "count", "(field) usize Array<T>:count = 0")
        exact(client, path, code, "~self.storage[self.count]", "~", "~T → void", "Destroys the value of the place immediately.")
        exact(client, path, code, "~self.storage[self.count]", "storage", "(field) T![] Array<T>:storage")
        exact(client, path, code, "~self.storage[self.count]", "[", "T* T![]:op[](self, usize index)", "Built-in operator.")
        exact(client, path, code, "next[i] :=", "[", "T* T![]:op[](self, usize index)", "Built-in operator.")
        exact(client, path, code, "self.storage[..self.count][index]", "[",
              "T![] T![]:op[..](self, usize..usize range)", "Built-in operator.")
        client.close(path)
        path = ROOT / "std/container/string.aoo"
        code = path.read_text("utf-8")
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        styles: dict[tuple[int, int], set[str]] = {}
        marked = token_map(client, path.as_uri(), code, styles)
        pos = point(code, code.index("bytes[index]!"))
        check("aooModification" in styles[pos["line"], pos["character"]], "lost mutable access through Array:op[]!")
        pos = point(code, code.index("u8![] op[..]!"))
        check(marked[(pos["line"], pos["character"])].kind == "type", "lost type color of u8![]")
        bang = (pos["line"], pos["character"] + len("u8"))
        check(marked[bang].kind == "type" and "aooModification" not in styles[bang], "marked a type qualifier as a mutation")
        exact(client, path, code, "self.bytes.len()", "len", ("usize Array<T>:len(self)", "T = u8"))
        exact(client, path, code, "self.bytes.clear()", "clear", ("void Array<T>:clear(self!)", "T = u8"),
              "Destroys the elements in reverse order and keeps the capacity.")
        client.close(path)
        path = ROOT / "tests/examples/shared_ptr.aoo"
        code = path.read_text("utf-8")
        client.open(path, code)
        exact(client, path, code, "if (auto cb = self.cb)", "auto", "auto = ControlBlock<T>!*")
        exact(client, path, code, "auto cb = self.cb else", "auto", "auto = ControlBlock<T>!*")


def c_signatures(compiler: Path, root: Path) -> None:
    path = root / "foreign.aoo"
    header = root / "foreign.h"
    header.write_bytes(b"""typedef unsigned long long size_t;
__declspec(allocator) __declspec(restrict) void *malloc(size_t size);
void free(void *_Block);
__attribute__((warn_unused_result)) int report(const char *, int x, ...);
_Noreturn void stop(int);
void callback(int (*fn)(const char*));
extern int total;
int match(int n);
typedef unsigned long Index;
enum Tone { Dark };""")
    source = """import "C":{malloc, free, report, stop, callback, total, match_ as dispatch, unsigned_long as ULong, Index as Offset, Dark as Shade};
i32 call(i32 n) => dispatch(n);
void sample<type T>() { free(malloc(1)); }
"""
    path.write_bytes(source.encode())
    program: Message = {"name": "C", "arguments": [path.name, header.name, "--no-std"]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        for version, uses in enumerate(("", "sample<u8>();", "sample<u8>(); sample<u32>();"), 1):
            code = source + "void run() { " + uses + " }"
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for snippet, word, aoo, c in (
                ("free(malloc", "free", "void free(~void*? _Block)", "void free(void *_Block)"),
                ("malloc(1)", "malloc", "void*? malloc(~usize size)", "void *malloc(size_t size)"),
                ("report", "report", "i32 report(~u8*?, ~i32 x, ...)", "int report(const char *, int x, ...)"),
                ("stop", "stop", "^ stop(~i32)", "void stop(int)"),
                ("callback", "callback", "void callback(~[]i32(~u8*?)? fn)", "void callback(int (*fn)(const char *))"),
            ):
                exact(client, path, code, snippet, word, "import " + aoo, prototype="(C) " + c)
            exact(client, path, code, "total", "total", "import (global) i32! total", prototype="(C) extern int total")
            for snippet, word, translated, original in (
                ("match_ as", "match_", "import i32 match_(~i32 n)", "int match(int n)"),
                ("as dispatch", "dispatch", "(alias = match_) i32 dispatch(~i32 n)", "int match(int n)"),
                ("dispatch(n)", "dispatch", "(alias = match_) i32 dispatch(~i32 n)", "int match(int n)"),
                ("as ULong", "ULong", "(alias = unsigned_long) ULong = u32", "unsigned long"),
                ("as Offset", "Offset", "(alias = Index) type Offset = u32", "typedef unsigned long Index"),
                ("as Shade", "Shade", "(alias = Dark) (global) i32 Shade", "Dark"),
            ):
                exact(client, path, code, snippet, word, translated, prototype="(C) " + original)


def hints(client: Client, path: Path, code: str, requested: Message | None = None) -> list[Message]:
    answer = client.request("textDocument/inlayHint", textDocument={"uri": path.as_uri()},
                            range=requested or span(code, 0, code))
    assert isinstance(answer, list), answer
    return cast(list[Message], answer)


def marked_hints(marked: str) -> tuple[str, list[Message]]:
    """Put each expected label between {| and |} in its insertion position."""
    code = ""
    expected: list[Message] = []
    while "{|" in marked:
        before, rest = marked.split("{|", 1)
        label, marked = rest.split("|}", 1)
        code += before
        expected.append({"position": point(code, len(code)), "label": label})
    return code + marked, expected


def inlay_hints(compiler: Path, root: Path) -> None:
    path = root / "implicit_hints.aoo"
    header = root / "implicit_hints.h"
    header.write_text("void cview(const unsigned char *p);", encoding="utf-8")
    marked = """import "C":cview;
type A { dup = auto; public u8 n; }
type Entry { public A data; }
type Short { public A p; }
type Port { public u64 port; }
enum E { Payload(A), Empty }
type Byte = u8;
type Flag = bool;
void take(~A entry) {}
void view(A entry) {}
A returnPlace(A p) { return {|dup |}p; }
A expressionBody(A p) => {|dup |}p;
Entry field(A p) => {data = {|dup |}p};
Short shorthand(A p) => {p{| = dup p|}};
Port shorthandConversion(u32 port) => {port{| = port as u64|}};
A[1] arrayElement(A p) => [ {|dup |}p];
E payload(A p) => Payload({|dup |}p);
A branch(bool c, A p, A q) => if (c) {|dup |}p else {|dup |}q;
A arm(u8 flag, A p, A q) => match flag { 1 => {|dup |}p; else => {|dup |}q; };
u64 numericBranch(bool c, u32 p, u16 q) => if (c) p{| as u64|} else q{| as u64|};
u64 numericArm(u8 flag, u32 p, u16 q) => match flag { 1 => p{| as u64|}; else => q{| as u64|}; };
u64 ordinary(u32 small) => small{| as u64|};
u64 bareSum(u8 a, u16 b) => {|(|}a{| as u16|} + b{|) as u64|};
u64 suffixOrder(u16 a, u8 b) => {|(|}a + b{| as u16|}{|) as u64|};
u64 groupedSum(u8 a, u16 b) => (a{| as u16|} + b){| as u64|};
u64 explicitlyTyped() => 1u32{| as u64|};
u8*? pointer(u8!* p) => p{| as u8*?|};
u8[] slice(u8![] p) => p{| as u8[]|};
u8 subscript(u8[] p, u16 k) => p[k{| as usize|}];
u8[] bounds(u8[] p, u16 k, u8 end) => p[k{| as usize|}..end{| as usize|}];
u8 withoutLiteral(u8[] p) => p[1 + 2];
u8[] withoutString() => "hello";
u32 noPrvalue(A p, Byte num, Flag c) {
    A v = A{n = 1};
    A x = dup p;
    u32 k = 1 + 2;
    Byte byte = num;
    Flag copied = c;
    take(~v);
    view(x);
    return k;
}
void consumption(A p, A q, A![] dst, A![] src, u8!* ptr) {
    A! to = {|dup |}p;
    to = {|dup |}q;
    take({|dup |}p);
    dst[0] := {|dup |}q;
    dst[1] := src[0];
    cview({|dup |}ptr);
}
u8* unwrap(A p, u8*? ptr) {
    auto {n} = p;
    Entry entry = {data = A{n = n}};
    Entry spread = {... = entry};
    u8* nonnull = ptr??;
    u8* fromElse = ptr else return nonnull;
    return {|dup |}fromElse;
}
u8* literalCast(u8!* q) => q as u8*;
u8[4] arrayCopy(u8[4] a) => {|dup |}a;
usize..usize rangeCopy(usize..usize a) => {|dup |}a;
[]u8() closureCopy([]u8() f) => {|dup |}f;
[u8*]u8() capture(u8* p) => [u8* captured = {|dup |}p] u8 () => *captured;
u64 unicode(u32 𐐀n) => /* 😺 */ 𐐀n{| as u64|};
"""
    code, expected = marked_hints(marked)
    path.write_bytes(code.encode())
    programs: list[Message] = [{"name": "Hints", "arguments": [path.name, header.name, "--no-std"]}]
    with server(compiler, root, programs) as client:
        check(client.capabilities["inlayHintProvider"] is True, repr(client.capabilities))
        client.open(path, code)
        problems = client.diagnostics(path)
        check(not problems, repr(problems))
        found = hints(client, path, code)
        check(found == expected, f"missing: {[x for x in expected if x not in found]}\nextra: {[x for x in found if x not in expected]}\n{found!r}")
        line = code.index("u64 unicode")
        check(hints(client, path, code, span(code, line, code[line:])) == expected[-1:], "UTF-16 subrange")
        end = code.index(";", line)
        check(not hints(client, path, code, span(code, line, code[line:end])), "range endpoint was included")
        rewritten = marked.replace("{|", "").replace("|}", "")
        client.edit(path, 2, rewritten)
        problems = client.diagnostics(path, 2)
        check(not problems, f"inserting the displayed hints produced diagnostics: {problems!r}")
        left = hints(client, path, rewritten)
        check(not left, f"hints survived their explicit spelling: {left!r}")

        broken, surviving = marked_hints("""u64 first(u32 n) => n{| as u64|};
u64 typeError(bool b) => b;
u64 parseError(u32 n) => n + ;
u64 last(u32 n) => n{| as u64|};
""")
        client.edit(path, 3, broken)
        issues = client.diagnostics(path, 3)
        check(any(x["code"].startswith("type.") for x in issues) and any(x["code"].startswith("parse.") for x in issues), repr(issues))
        check(hints(client, path, broken) == surviving, "an error removed an unrelated hint")


def closure_captures(compiler: Path, root: Path) -> None:
    path = root / "closure_captures.aoo"
    code = """type Box { public [u64!]u64() cb; }
u64 sample(u64 base) {
    auto! next = [u64! count = base] u64 () { count++; return count; };
    auto nested = [base] u64 () {
        auto inner = [base] u64 () => base;
        return inner();
    };
    auto read = &next;
    auto ptr = &next!;
    ([u64!]u64())[1]! list = [[u64! n = 0] u64 () { n++; return n; }];
    Box! box = {cb = [u64! number = 9] u64 () { number++; return number; }};
    u64() shared = ([u64! running = 0] u64 () { running++; return running; }) as auto;
    return next() + box.cb() + shared() + nested() + (*ptr)() + list[0]();
}
T specialized<type T>(T genericBase) {
    auto echo = [genericBase] T () => genericBase;
    return echo();
}
u64 widen(u32 n) => ([u64 x = n] u64 () => x)();
i32 main() => specialized<i32>(9) + sample(3) as i32;
"""
    path.write_bytes(code.encode())
    with server(compiler, root) as client:
        client.open(path, code)
        uri = path.as_uri()
        for version, facts in ((1, "i32"), (2, "u8")):
            if version == 2:
                code = code.replace("specialized<i32>(9)", "specialized<u8>(9) as i32")
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for snippet, word, target, signature in (
                ("count = base", "count", "count = base", "(capture) u64! count"),
                ("return count", "count", "count = base", "(capture) u64! count"),
                ("[base] u64 () {", "base", "sample(u64 base)", "(capture) auto base\n\nauto = u64"),
                ("[base] u64 () =>", "base", "[base] u64 () {", "(capture) auto base\n\nauto = u64"),
                ("=> base;", "base", "[base] u64 () =>", "(capture) auto base\n\nauto = u64"),
                ("[genericBase] T", "genericBase", "(T genericBase)", f"(capture) auto genericBase\n\nauto = {facts} if (T = {facts})"),
                ("=> genericBase;", "genericBase", "[genericBase] T", f"(capture) auto genericBase\n\nauto = {facts} if (T = {facts})"),
            ):
                at = code.index(snippet) + snippet.index(word)
                dest = code.index(target) + target.index(word)
                hover(client, uri, code, at, word, signature)
                check(definition(client, uri, code, at) == {"uri": uri, "range": span(code, dest, word)}, snippet)

            styles: dict[tuple[int, int], set[str]] = {}
            colors = token_map(client, uri, code, styles)
            for snippet, word, modified in (
                ("next() +", "next", True), ("box.cb()", "box", False), ("cb() +", "cb", True),
                ("&next;", "next", False), ("shared() +", "shared", False), ("nested() +", "nested", False),
                ("ptr)()", "ptr", True), ("list[0]()", "list", True),
            ):
                location = point(code, code.index(snippet) + snippet.index(word))
                key = location["line"], location["character"]
                check(colors[key].text == word and ("aooModification" in styles[key]) == modified, repr((snippet, styles[key])))
            label: Message = {"position": point(code, code.index("x = n]") + len("x = n")), "label": " as u64"}
            check(label in hints(client, path, code), "capture initializer lost its conversion hint")


def generic_inlay_hints(compiler: Path, root: Path) -> None:
    path = root / "generic_implicit_hints.aoo"
    marked = """T* pointer<type T>(T* p) => {|dup |}p;
T![] storage<type T>(T![] s) => {|dup |}s;
T[] immutable<type T>(T![] s) => s{| as T[]|};
T*? nullable<type T>(T!* p) => p{| as T*?|};
T dependent<type T>(~T p) => p;
T[] variable<type T, type U>(U s) => s;
u64 widening<type T>(u32 n) => n{| as u64|};
type Box<type T> { public T* p; public T[] s; }
Box<T> packed<type T>(T* p, T![] s) => {p{| = dup p|}, s{| = s as T[]|}};
type CopyBox<type T> { dup = auto; public T value; }
CopyBox<T> copyBox<type T>(CopyBox<T> value) => value;
T[2] copyArray<type T>(T[2] value) => value;
"""
    code, expected = marked_hints(marked)
    path.write_bytes(code.encode())
    source = code
    with server(compiler, root) as client:
        for version, calls in enumerate((
            "",
            "pointer<u8>(p); storage<u8>(s); immutable<u8>(s); nullable<u8>(mut); dependent<u8>(0); variable<u8, u8![]>(s); widening<u8>(n); packed<u8>(p, s); copyBox<u8>({value = 1}); copyArray<u8>([1, 2]);",
            "pointer<u8>(p); pointer<u16>(p16); storage<u8>(s); storage<u16>(s16); immutable<u8>(s); immutable<u16>(s16); "
            "nullable<u8>(mut); nullable<u16>(mut16); dependent<u8>(0); dependent<u16>(0); variable<u8, u8![]>(s); "
            "variable<u8, u8[]>(s as u8[]); widening<u8>(n); packed<u8>(p, s); widening<u16>(n); packed<u16>(p16, s16); copyBox<u16>({value = 1}); copyArray<u16>([1, 2]);",
        ), 1):
            source = code + ("void use(u8* p, u16* p16, u8![] s, u16![] s16, u8!* mut, u16!* mut16, u32 n) { " + calls + " }" if calls else "")
            if version == 1:
                client.open(path, source)
            else:
                client.edit(path, version, source)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            check(hints(client, path, source) == expected, f"version {version}: {hints(client, path, source)!r}")
        explicit = marked.replace("{|", "").replace("|}", "") + source[len(code):]
        client.edit(path, 4, explicit)
        check(not (diagnostics := client.diagnostics(path, 4)), repr(diagnostics))
        check(not hints(client, path, explicit), "generic hints survived their explicit spelling")


def branch_inlay_hints(compiler: Path, root: Path) -> None:
    path = root / "branch_inlay_hints.aoo"
    marked = """enum Result { Ok(u8*), else: Missing, Other }
trait Feature {}
trait Feature in u8 {}
bool hasFeature() => Feature in u8;
u64 widened(bool c, u32 x, u32 y) => if (c) x{| as u64|} else y{| as u64|};
u8*? nullable(bool c, u8!* x, u8!* y) => if (c) x{| as u8*?|} else y{| as u8*?|};
u8[] readable(bool c, u8![] x, u8![] y) => if (c) x{| as u8[]|} else y{| as u8[]|};
i64 matched(u8 k, i32 x, i32 y) => match k { 0 => x{| as i64|}; else => y{| as i64|}; };
void recover(u8*? q, u8* p, u8!* m, ~Result r) {
    u8* direct = q else {|dup |}p;
    u8* block = q else { break {|dup |}p; };
    u8* cast = q else m{| as u8*|};
    u8* recoveredMatch = r else match { Missing => {|dup |}p; Other => m{| as u8*|}; };
}
"""
    code, expected = marked_hints(marked)
    path.write_bytes(code.encode())
    with server(compiler, root) as client:
        client.open(path, code)
        check(not (diagnostics := client.diagnostics(path)), repr(diagnostics))
        check((actual := hints(client, path, code)) == expected, f"{actual!r} != {expected!r}")
        explicit = marked.replace("{|", "").replace("|}", "")
        client.edit(path, 2, explicit)
        check(not (diagnostics := client.diagnostics(path, 2)), repr(diagnostics))
        check(not hints(client, path, explicit), "branch hints survived their explicit spelling")


def invariant_generic_hints(compiler: Path, root: Path) -> None:
    path = root / "invariant_hints.aoo"
    prelude = """type In { dup = auto; public u8 value; }
type W<type T> { dup = auto; public T item; }
type Holder { public In i; public u64 k; }
enum Opt { Some(u8*), None }
void takeIn(~In item) {}
void take(~u8* item) {}
void view(u8* item) {}
u8* pass(u8* item) => dup item;
"""
    params = "bool c, In i, W<u8> w, u32 k, u64 g, u8* q, u8!* p, u8*? z, u8*![] dst, u64!* tp"
    args = "c, i, w, k, g, q, p, z, dst, tp"
    body = """{
    In a = {|dup |}i;
    W<u8> b = {|dup |}w;
    takeIn({|dup |}i);
    Holder h = {i = {|dup |}i, k = k{| as u64|}};
    Holder sh = {i{| = dup i|}, k{| = k as u64|}};
    In[1] arr = [ {|dup |}i];
    Opt o = Some({|dup |}q);
    u64! total = k{| as u64|};
    if k{| as u64|} < g { total += k{| as u64|}; }
    if k{| as u64|} == g { total += 1; }
    if q{| as u8*?|} == z { total += 2; }
    for usize x in 0..k{| as usize|} { total += 1; }
    u8 indexed = p[k{| as usize|}];
    u8* offset = q + k{| as usize|};
    u64 shifted = {|(|}k << 2u8{|) as u64|};
    u64 parens = (k + 1){| as u64|};
    *tp = k{| as u64|};
    auto sum = *tp + k{| as u64|};
    u8* recovered = z else p{| as u8*|};
    u8* fallback = z else {|dup |}q;
    u8* fromBlock = z else { break {|dup |}q; };
    u8* choice = if (c) {|dup |}q else {|dup |}offset;
    u8* arm = match k { 0 => {|dup |}choice; else => {|dup |}q; };
    u8*? optional = p{| as u8*?|};
    u8*! changed = {|dup |}q;
    changed = {|dup |}offset;
    dst[0] := {|dup |}q;
    dst[1] := dst[0];
    take({|dup |}q);
    view(q);
    take(pass(q));
    take(dup q);
    take(~changed);
    auto captured = [u8* v = {|dup |}q] u8* () => {|dup |}v;
    u64 widened = 1u32{| as u64|};
    u64 noLiteralHint = 1 + 2;
}
"""
    variants: list[tuple[str, str, bool]] = [("", "", False)]
    variants.extend(("<type T>", "sample<u8>(" + args + ");" + extra, False)
                    for extra in ("", "sample<u16>(" + args + ");"))
    variants.insert(1, ("<type T>", "", False))
    variants.append(("", "", True))
    variants.extend(("<type T>", calls, True) for calls in (
        "",
        "Harness<u8> h = {unit = i}; h.sample(" + args + ");",
        "Harness<u8> h = {unit = i}; h.sample(" + args + "); Harness<u16> j = {unit = i}; j.sample(" + args + ");",
    ))
    reference: dict[bool, list[Message]] = {}
    with server(compiler, root) as client:
        for version, (params_type, calls, method) in enumerate(variants, 1):
            if method:
                prefix = f"{prelude}type Harness{params_type} {{ public In unit; public void sample(self, {params}) "
                marked_body = body.replace("    In a = ", "    In member = {|dup |}self.unit;\n    In a = ", 1)
                suffix = "}\n"
            else:
                prefix = f"{prelude}void sample{params_type}({params}) "
                marked_body, suffix = body, ""
            if calls:
                suffix += f"void instantiate({params}) {{ {calls} }}\n"
            plain, expected = marked_hints(marked_body)
            source = prefix + plain + suffix
            if version == 1:
                path.write_bytes(source.encode())
                client.open(path, source)
            else:
                client.edit(path, version, source)
            check(not (diagnostics := client.diagnostics(path, version)), f"variant {version}: {diagnostics!r}")
            actual = hints(client, path, source, span(source, len(prefix), plain))
            origin = point(source, len(prefix))
            relative: list[Message] = []
            for item in actual:
                pos = item["position"]
                line = pos["line"] - origin["line"]
                column = pos["character"] - (origin["character"] if line == 0 else 0)
                relative.append({"position": {"line": line, "character": column}, "label": item["label"]})
            check(relative == expected, f"variant {version} missing {[x for x in expected if x not in relative]} "
                  f"extra {[x for x in relative if x not in expected]} actual {relative!r}")
            check(relative == reference.setdefault(method, relative), f"variant {version} diverged from the ordinary check")


def partial_instance_hints(compiler: Path, root: Path) -> None:
    path = root / "partial_instance_hints.aoo"
    code, expected = marked_hints("""void selected<type T>(u32 n, u8* ptr) {
    if T == u8 {
        u64 large = n{| as u64|};
        u8* copy = {|dup |}ptr;
    }
}
""")
    path.write_bytes(code.encode())
    with server(compiler, root) as client:
        for version, calls in enumerate(("", "selected<u8>(n, p);", "selected<u16>(n, p);",
                                         "selected<u8>(n, p); selected<u16>(n, p);", ""), 1):
            source = code + (f"void use(u32 n, u8* p) {{ {calls} }}" if calls else "")
            if version == 1:
                client.open(path, source)
            else:
                client.edit(path, version, source)
            check(not (diagnostics := client.diagnostics(path, version)), repr(diagnostics))
            actual = hints(client, path, source)
            check(actual == expected, f"variant {version}: {actual!r}")


def inlay_refresh(compiler: Path, root: Path) -> None:
    path = root / "refresh_hints.aoo"
    code, expected = marked_hints("u64 widened(u32 n) => n{| as u64|};")
    path.write_text(code, encoding="utf-8")
    capability: Message = {"workspace": {"inlayHint": {"refreshSupport": True}}}
    with server(compiler, root, capabilities=capability) as client:
        client.open(path, code)
        for version in (1, 2):
            check(not client.diagnostics(path, version), "unexpected refresh fixture diagnostics")
            request = client.receive()
            check(request.get("method") == "workspace/inlayHint/refresh" and "id" in request, repr(request))
            client.reply(request)
            check(hints(client, path, code) == (expected if version == 1 else []), "stale hints after refresh")
            if version == 1:
                code = code.replace("u32", "u64")
                client.edit(path, 2, code)


def standard_inlay_hints(compiler: Path) -> None:
    path = ROOT / "std/container/array.aoo"
    source = path.read_text(encoding="utf-8")
    marked = source.replace("return self.storage;", "return {|dup |}self.storage;").replace(
        "self.storage = next;", "self.storage = {|dup |}next;").replace(
        "T[] op[..](self, usize..usize range) => self.storage[..self.count][range];",
        "T[] op[..](self, usize..usize range) => self.storage[..self.count][range]{| as T[]|};")
    _, expected = marked_hints(marked)
    check(len(expected) == 3, repr(expected))
    with server(compiler, ROOT) as client:
        client.open(path, source)
        diagnostics = client.diagnostics(path)
        check(not diagnostics, repr(diagnostics))
        check(hints(client, path, source) == expected, repr(hints(client, path, source)))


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
void concrete(i32 x) {
    Bin<i32> b = Bin<i32>:make(x);
    auto value = b.get();
    Bytes<auto> bytes = [1, 2];
}
"""
    one = "void one(Bin<u8> a, Match<u8> pair) { use<u8>(a, 0, pair); sized<2>([0; 3]); parameter<2>([0; 3]); returns<2>([0; 3]); }\n"
    two = "void two(Bin<i32> a, Match<i32> pair) { use<i32>(a, 0, pair); sized<3>([0; 4]); parameter<3>([0; 4]); returns<3>([0; 4]); }\n"
    program: Message = {"name": "alias-hovers", "arguments": [app.name, library.name, "--no-std"]}
    imported = "(alias = shapes:Bag) type Bin = Store"
    docs = "Also known as Store."
    with server(compiler, root, [program], capabilities=MARKDOWN, stdio=True) as client:
        client.open(library, source)
        for version, suffix in enumerate(("", one, two, one + two, two + one, ""), 1):
            code = base + suffix
            if version == 1:
                client.open(app, code)
            else:
                client.edit(app, version, code)
            check(not (issues := client.diagnostics(app, version)), repr(issues))
            exact(client, library, source, "type Bag = Store", "Bag",
                  ("export type Bag = Store", "type Store<type E, usize N := 1>"), docs)
            exact(client, library, source, "visible(Bag", "Bag",
                  ("export type Bag = Store", "Bag<u8> = Store<u8, 1usize>"), docs)
            exact(client, app, code, "Bag as Bin", "Bin", (imported, "type shapes:Store<type E, usize N := 1>"), docs)
            exact(client, app, code, "Wrap<L>", "Wrap",
                  ("import type shapes:Wrap<type W> = Bag<W>", "Wrap<L> = shapes:Store<L, 1usize>"))
            for snippet in ("Bin<U> a", "Bin<U> b", "Bin<U>:make"):
                exact(client, app, code, snippet, "Bin", (imported, "Bin<U> = shapes:Store<U, 1usize>"), docs)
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
            exact(client, app, code, "Byte sample", "Byte", "type Byte = u8")
            exact(client, app, code, "Byte sample", "sample", ("(local) Byte sample", "Byte = u8"))
            exact(client, app, code, "Bin<i32>:make", "make",
                  ("Store<E, N> Store<E, N>:make(E x)", "E = i32\nN = 1\nBin<i32> = shapes:Store<i32, 1usize>"), "Creates a store.")
            exact(client, app, code, "Bytes<auto>", "Bytes", ("import type shapes:Bytes<usize N := 2> = u8[N]", "Bytes<auto> = u8[2]"))
            exact(client, app, code, "Again<\n", "Again",
                  ("import type shapes:Again = Wrap", "Again<\n        U\n    > = shapes:Store<U, 1usize>"))
            for snippet, word in (("Dynamic<N> data", "Dynamic"), ("Dynamic<N> input", "Dynamic"),
                                  ("Dynamic<N> input", "input"), ("Dynamic<N> returns", "Dynamic")):
                at = code.index(snippet) + snippet.index(word)
                value = client.request("textDocument/hover", textDocument={"uri": app.as_uri()}, position=point(code, at))
                display = hover_text(value)
                for invocation, count, length in ((one, 2, 3), (two, 3, 4)):
                    row = f"Dynamic<N> = u8[{length}] if (N = {count})"
                    check((row in display) == (invocation in suffix), repr((snippet, value)))
            jump = definition(client, app.as_uri(), code, code.index("Bin<U>:make") + len("Bin<U>:"))
            check(jump == {"uri": library.as_uri(), "range": span(source, source.index("make"), "make")}, repr(jump))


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


def hover_sections(compiler: Path, root: Path) -> None:
    path = root / "hover_sections.aoo"
    code = ('import std:io:print;\nimport module std:io;\nimport std:panic;\n'
            'i32 main() { print("Hello, World!\\n"); return 0; }')
    declaration = ("import void std:io:print<u8[auto]... Pieces, type... Ts>(Ts... args) "
                   "if piecesLenValid<Pieces:len, Ts:len>")
    details = "Pieces = (pack)\nTs = (pack u8[14])\nargs:len = 1"
    for plaintext in (False, True):
        with server(compiler, root, capabilities=None if plaintext else MARKDOWN) as client:
            client.open(path, code)
            check(not client.diagnostics(path), "valid hover example has diagnostics")
            exact(client, path, code, 'print("', "print", (declaration, details), "Writes to standard output.",
                  plaintext=plaintext)
            exact(client, path, code, "module std:io", "io", "import module std:io", plaintext=plaintext)
            exact(client, path, code, "std:panic", "panic", "import ^ std:panic(u8[] message)", plaintext=plaintext)


def generic_reexport_hover(compiler: Path, root: Path) -> None:
    library, relay, app = (root / name for name in ("hover_base.aoo", "hover_relay.aoo", "hover_app.aoo"))
    files = {
        library: "module base:types; export type Item<type T> {}",
        relay: "module relay; export base:types:Item;",
        app: "import relay:Item; import relay:Item as Local; void use(Item<u8> first, Local<i32> second) {}",
    }
    for path, contents in files.items():
        path.write_bytes(contents.encode())
    program: Message = {"name": "hover-reexport", "arguments": ["--no-std", *(path.name for path in files)]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        for path, contents in files.items():
            client.open(path, contents)
        check(not client.diagnostics(app), "valid re-export has diagnostics")
        exact(client, library, files[library], "type Item", "Item", "export type Item<type T>")
        exact(client, relay, files[relay], "types:Item", "Item", "export type base:types:Item<type T>")
        exact(client, app, files[app], "Item<u8>", "Item", "import type base:types:Item<type T>")
        exact(client, app, files[app], "Local<i32>", "Local", "(alias = base:types:Item) type Local<type T>")
        check(definition(client, app.as_uri(), files[app], files[app].index("Local<i32>")) ==
              {"uri": library.as_uri(), "range": span(files[library], files[library].index("Item"), "Item")},
              "aliased re-export lost the original definition")


def sticky_hover_bindings(compiler: Path, root: Path) -> None:
    container, memory, client_file = (ROOT / "std/container/array.aoo", ROOT / "std/mem.aoo", root / "bindings.aoo")
    imported = ("import std:container:Array as Arr;\r\n"
                "import std:container:Array as Buffer;\r\n"
                "import module std:io as io2;\r\n"
                "type Array {}\r\n"
                "void use(Arr<u8> entries, Buffer<u8> spare, Array same) { io2:println(\"ok\"); }")
    container_text = container.read_bytes().decode()
    memory_text = memory.read_bytes().decode()
    array_docs = "An owned sequence of elements. Growth invalidates pointers and slices into it."
    clone_docs = "A value that can make an independent copy of itself."
    with server(compiler, root) as client:
        for path, text in ((container, container_text), (memory, memory_text), (client_file, imported)):
            client.open(path, text)
        for snippet in ("type Array<", "Array<T> new"):
            exact(client, container, container_text, snippet, "Array", "export type Array<type T>", array_docs, plaintext=True)
        for snippet in ("std:{Clone", "if Clone in T"):
            exact(client, container, container_text, snippet, "Clone", "import trait std:Clone", clone_docs, plaintext=True)
        exact(client, container, container_text, "mem:{allocRaw", "allocRaw",
              "import void*? std:mem:allocRaw(usize size)", plaintext=True)
        exact(client, client_file, imported, ":Array as Arr", "Array",
              "import type std:container:Array<type T>", array_docs, plaintext=True)
        for name, snippets in (("Arr", ("as Arr", "Arr<u8>")), ("Buffer", ("as Buffer", "Buffer<u8>"))):
            for snippet in snippets:
                expected = f"(alias = std:container:Array) type {name}<type T>"
                exact(client, client_file, imported, snippet, name, expected, array_docs, plaintext=True)
        exact(client, client_file, imported, "Array same", "Array", "type Array", plaintext=True)
        for snippet in ("as io2", "io2:println"):
            exact(client, client_file, imported, snippet, "io2", "(alias = std:io) module io2", plaintext=True)
        exact(client, memory, memory_text, "free as", "free", "import void free(~void*? _Block)", plaintext=True, prototype="(C) void free(void *_Block)")
        for snippet in ("as release", "release(p as"):
            exact(client, memory, memory_text, snippet, "release",
                  "(alias = free) void release(~void*? _Block)", plaintext=True, prototype="(C) void free(void *_Block)")
        exact(client, memory, memory_text, "free<", "free", "export void free<type T>(T!* p)", plaintext=True)

def comptime_value_hovers(compiler: Path, root: Path) -> None:
    path = root / "comptime_value_hovers.aoo"
    definitions = r'''void collect<u8[auto]... Pieces, type... Ts>(Ts... values) {}
void show<u8[2] Bytes := "hi">() {}
void use(u32 n) {
    collect(f"Hello, World!\n");
    collect(f"Hello, World!\x0a");
    collect(fr#"C:\{{a}}{n}"#);
    collect(f"é {{literal}} {n}\u{1F680}");
    show();
    i8 minimum = - (0x80i8);
    i8 negative = -56i8;
    u32 bits = f32:fromBits(bits := 0x7f800001).toBits();
    f64 infinity = f64:inf;
'''
    shared = ('    collect<"A">();\n', '    collect<u8[1] [65]>();\n')
    with server(compiler, root, capabilities=MARKDOWN) as client:
        for version, calls in enumerate((shared, shared[::-1]), 1):
            source = definitions + "".join(calls) + "}"
            if version == 1:
                client.open(path, source)
            else:
                client.edit(path, version, source)
            check(not (issues := client.diagnostics(path, version)), repr(issues))
            uri = path.as_uri()
            for snippet, word, expected in (
                ('collect(f"Hello, World!\\n', "collect", r'Pieces = (pack "Hello, World!\n")'),
                ('collect(f"Hello, World!\\x0a', "collect", r'Pieces = (pack "Hello, World!\x0a")'),
                ('collect(fr#', "collect", r'Pieces = (pack r#"C:\{a}"#, r#""#)'),
                ('collect(f"é', "collect", r'Pieces = (pack "é {literal} ", "\u{1F680}")'),
                ('collect<"A">', "collect", 'Pieces = (pack "A")'),
                ("collect<u8[1]", "collect", "Pieces = (pack u8[1] [65])"),
                ("show();", "show", 'Bytes = "hi"'),
                ("0x80i8", "0x80i8", "(literal) i8 = -128"),
                ("56i8", "56i8", "(literal) i8 = -56"),
                (":fromBits(", "fromBits", "f32 f32:fromBits(u32 bits)"),
                (".toBits()", "toBits", "u32 f32:toBits(self)"),
                ("f64:inf", "inf", "f64 f64:inf"),
            ):
                hover(client, uri, source, source.index(snippet) + snippet.index(word), word, expected)


def uninstantiated_trait_methods(compiler: Path, root: Path) -> None:
    path = root / "uninstantiated_trait_methods.aoo"
    base = """trait Sink { void put(self!); void all(self!) { self.put(); } }
type Stream { public void direct(self!) {} void hidden(self!) {} trait Sink { void put(self!) {} } }
type Alias = Stream;
trait Conditional { void choose(self!); }
type Box<type T> {}
trait Conditional in Box<type T> if T == u8 { void choose(self!) {} }
void unused<type T>() {
    Stream! out {};
    out.direct(); out.put(); out.all();
    Alias! alias {};
    alias.put();
    Box<u8>! selected {};
    selected.choose();
}
"""
    use = "void use() { unused<i32>(); }\n"
    with server(compiler, root, capabilities=MARKDOWN, stdio=True) as client:
        for version, extra in enumerate(("", use, ""), 1):
            code = base + extra
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            check(not (issues := client.diagnostics(path, version)), repr(issues))
            styles: dict[tuple[int, int], set[str]] = {}
            marked = token_map(client, path.as_uri(), code, styles)
            for call, word, target, title in (
                ("out.direct", "direct", "void direct", "void Stream:direct(self!)"),
                ("out.put", "put", "void put(self!) {}", "void Stream:put(self!)"),
                ("out.all", "all", "void all", "void Sink:all(self!)"),
                ("alias.put", "put", "void put(self!) {}", "void Stream:put(self!)"),
                ("selected.choose", "choose", "void choose(self!) {}", "void Box<type T>:choose(self!)"),
            ):
                check_use(client, path, code, marked, call, word, target, "method", title)
                at = point(code, code.index(call) + call.index(word))
                check("aooModification" in styles[at["line"], at["character"]], f"Missing mutable receiver at {call}")

        code = base + """trait Other { void put(self!); }
type Both { trait Sink { void put(self!) {} } trait Other { void put(self!) {} } }
void unknown<type T>(T! item) {
    Stream! out {}; out.hidden();
    Both! both {}; both.put();
    Box<i32>! disabled {}; disabled.choose();
    item.put();
}
"""
        client.edit(path, 4, code)
        client.diagnostics(path, 4)
        for call in ("out.hidden", "both.put", "disabled.choose", "item.put"):
            at = code.index(call) + call.index(".") + 1
            check(not definition(client, path.as_uri(), code, at), f"Unexpected target for {call}")


def symbolic_generic_hovers(compiler: Path, root: Path) -> None:
    path = root / "symbolic_generic_hovers.aoo"
    base = """void consume<type T>(T input) {}
void consumeArray<type T, usize N>(T[N] values) {}
void forward<type U>(U value, U[4] input) { consume(value); consumeArray(input); }
void collect<u8[auto]... Text, type... Ts>(Ts... args) {}
void relay<u8[auto]... Source, type... U>(U... items) { collect<...Source>(...items); }
void fixed(u8... args) {}
void forwardFixed(u8... args) { fixed(...args); }
type Ints { public i32 first; public u32 second; }
type Floats { public f64 first; public u64 second; }
void gather<type T, type U, usize N>(T first, U second, u8[N] items) {}
void defaulted<type T := u8>(T item) {}
void inspect<type A, bool Flag>(A pair, u8[4] items) { gather(pair.first, pair.second, items); defaulted(pair.first); }
"""
    first = "void checkFirst(Ints pair, u8[4] items) { forward<i32>(0, [0; 4]); relay(f\"hello\"); forwardFixed(1); inspect<Ints, true>(pair, items); }\n"
    second = "void checkSecond(Floats pair, u8[4] items) { forward<f64>(0.0, [0.0; 4]); relay(f\"value {1u8}\"); forwardFixed(1, 2); inspect<Floats, true>(pair, items); }\n"
    expected = ("N = 4", "N = 4\n\nif (A = Ints, Flag = true)\nT = i32\nU = u32",
                "N = 4\n\nif (A = Floats, Flag = true)\nT = f64\nU = u64\n\nif (A = Ints, Flag = true)\nT = i32\nU = u32", "N = 4")
    with server(compiler, root, capabilities=MARKDOWN, stdio=True) as client:
        for version, (extra, groups) in enumerate(zip(("", first, first + second, ""), expected, strict=True), 1):
            code = base + extra
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            check(not (issues := client.diagnostics(path, version)), repr(issues))
            exact(client, path, code, "consume(value)", "consume", ("void consume<type T>(T input)", "T = U"))
            exact(client, path, code, "consumeArray(input)", "consumeArray",
                  ("void consumeArray<type T, usize N>(T[N] values)", "T = U\nN = 4"))
            exact(client, path, code, "collect<...Source>", "collect",
                  ("void collect<u8[auto]... Text, type... Ts>(Ts... args)", "Text = Source\nTs = U\nargs:len = items:len"))
            exact(client, path, code, "fixed(...args)", "fixed", "void fixed(u8... args)")
            exact(client, path, code, "gather(pair", "gather", ("void gather<type T, type U, usize N>(T first, U second, u8[N] items)", groups))
            fallback = ("", "T = i32 if (A = Ints, Flag = true)",
                        "T = f64 if (A = Floats, Flag = true)\nT = i32 if (A = Ints, Flag = true)", "")[version - 1]
            exact(client, path, code, "defaulted(pair.first)", "defaulted", ("void defaulted<type T := u8>(T item)", fallback))


def standard_forwarded_packs(compiler: Path, root: Path) -> None:
    output, sink, app = ROOT / "std/io/print.aoo", ROOT / "std/io/byte_sink.aoo", root / "pack_app.aoo"
    code, trait = output.read_bytes().decode(), sink.read_bytes().decode()
    base = "import std:io:{print, println, eprint, eprintln};\n"
    one = 'print(f"Hello, World!\\n"); println(f"line"); eprint(f"error"); eprintln(f"error line");'
    two = 'print(f"value {1u8}"); println(f"value {1u8}"); eprint(f"value {1u8}"); eprintln(f"value {1u8}");'
    program: Message = {"name": "app", "arguments": [app.name, str(ROOT / "std")]}
    signature = ("void ByteSink:appendFormat<u8[auto]... Pieces, type... Ts>(self!, Ts... args) "
                 "if Pieces:len == 0 || Pieces:len == Ts:len + 1")
    docs = "Appends the bytes of its arguments and any formatted text pieces."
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


HOVER_LIMITS = {"groups": 5, "lines": 12, "characters": 1000, "condition": 80, "pack": 8}


def hover_sections_text(answer: Message) -> str:
    contents = answer["contents"]
    if not isinstance(contents, list):
        return contents["value"]
    return "\n\n".join(part.split("\n", 1)[1].rsplit("\n", 1)[0] if part.startswith("```") else part for part in contents)


def observed_member_targets(compiler: Path, root: Path) -> None:
    path = root / "observed_member_targets.aoo"
    kinds = range(HOVER_LIMITS["groups"] + 4)
    base = "".join(f"type Item{i} {{ public u8 count;\n/// {'Different.' if i == kinds[-1] else 'Shared.'}\n"
                   f"public void work(self{'!' if i == kinds[-1] else ''}) {{}} }}\n" for i in kinds)
    base += "void use<type T>(T! item) { auto count = item.count; item.work(); }\n"
    base += "type Other { public void work(self) {} }\nvoid other(Other item) { item.work(); }\n"
    calls = [f"void use{i}(Item{i}! item) {{ use<Item{i}>(item!); }}\n" for i in kinds]
    uri = path.as_uri()
    with server(compiler, root, capabilities=MARKDOWN, stdio=True) as client:
        previous: str | None = None
        for version, items in enumerate(([], calls[:1], calls[-1:], calls, calls[::-1], []), 1):
            code = base + "".join(items)
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            check(not (issues := client.diagnostics(path, version)), repr(issues))
            at = code.index("item.work") + len("item.")
            location = definition(client, uri, code, at)
            pos = point(code, at)
            answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=pos)
            if not items:
                check(location is None and answer is None, repr((location, answer)))
                continue
            styles: dict[tuple[int, int], set[str]] = {}
            marked = token_map(client, uri, code, styles)
            key = pos["line"], pos["character"]
            check(marked[key] == Token("work", "method", False), repr(marked.get(key)))
            check(("aooModification" in styles[key]) == (calls[-1] in items), repr(styles[key]))
            check(answer and answer["range"] == span(code, at, "work"), repr(answer))
            assert answer
            display = hover_sections_text(answer)
            local = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, code.index("count =")))
            assert local
            check("auto = u8 if (T = Item" in hover_sections_text(local), repr(local))
            if len(items) == 1:
                check(isinstance(location, dict) and "if (T = Item" in display, repr((location, display)))
            else:
                check(isinstance(location, list) and len(location) == len(calls), repr(location))
                check("Shared." not in display and "Different." not in display, display)
                check(display.count("if (") == HOVER_LIMITS["groups"] and display.endswith("... and 4 more"), display)
                if previous is not None:
                    check(display == previous, repr((display, previous)))
                previous = display
            related = client.request("textDocument/documentHighlight", textDocument={"uri": uri}, position=pos)
            definitions = location if isinstance(location, list) else [location]
            check(related == [{"range": match, "kind": 1} for match in
                              [*(item["range"] for item in definitions), span(code, at, "work")]], repr(related))


def mixed_instance_operators(compiler: Path, root: Path) -> None:
    path = root / "mixed_instance_operators.aoo"
    base = """trait Shape {}
type Num {
    dup = auto;
    bool op if(self) => true;
    /// Convert a Num to an integer.
    op i64(~self) => 1;
    bool op==(self, Num other) => true;
    Num op+(self, Num other) => {};
    u32 value = 0;
    u32* op[](self, usize index) => &self.value;
    public u32 len(self!) => 0;
    trait Shape {}
}
void calc<type T>(T x) { auto sum = x + x; bool eq = x == x; auto q = x as i64; }
void check<type T>(T x) { if x {} }
void at<type T>(T x) { auto n = x[0]; }
void length<type T>(T! x) { auto len = x.len(); }
bool shape<type T>() => Shape in T;
"""
    first = "void f(Num! x) { calc<Num>(x); check<Num>(x); at<Num>(x); length<Num>(x!); shape<Num>(); }\n"
    second = "void g(u8 x, bool b, u32[]! s) { calc<u8>(x); check<bool>(b); at<u32[]>(s); length<u32[]>(s!); shape<u8>(); }\n"
    uri = path.as_uri()
    with server(compiler, root, capabilities=MARKDOWN, stdio=True) as client:
        saved: list[str] = []
        for version, add in enumerate(("", first, second, first + second, second + first, ""), 1):
            code = base + add
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            check(not [issue for issue in client.diagnostics(path, version) if issue["severity"] == 1], code)
            if version not in (4, 5):
                continue
            views = []
            for context, word in (("x + x", "+"), ("x == x", "=="), ("x as i64", "as"), ("if x", "if"), ("x[0]", "["), ("x.len()", "len"), ("Shape in T", "in")):
                at = code.index(context) + context.index(word)
                answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
                check(answer and answer["range"] == span(code, at, word), repr((context, answer)))
                assert answer
                display = hover_sections_text(answer)
                check(display.count("if (") == 2, repr((context, display)))
                check("Built-in operator." not in display and "Convert a Num to an integer." not in display, display)
                if word == "in":
                    check("Shape in T = true if (T = Num)" in display and "Shape in T = false if (T = u8)" in display, display)
                else:
                    check(isinstance(definition(client, uri, code, at), dict), repr((context, display)))
                if word == "==":
                    check(client.request("textDocument/documentHighlight", textDocument={"uri": uri}, position=point(code, at)) == [], context)
                views.append(display)
            if saved:
                check(views == saved, repr((views, saved)))
            saved = views


def instance_hover_budget(compiler: Path, root: Path) -> None:
    path = root / "instance_hover_budget.aoo"
    base = "void compute<type T, u8[auto]... Tags>(T x) { auto sum = x + x; auto cast = (x + x) as u64; }\n"
    tags = "abcdefghijklmnop" * 4
    cases = ("u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64")
    calls = [f'void use{i}() {{ compute<{t}, ' + ", ".join([f'"{tags}{i}"'] * 12) + ">(1); }\n" for i, t in enumerate(cases)]
    seen: list[str] = []
    for capabilities in (None, MARKDOWN):
        with server(compiler, root, capabilities=capabilities, stdio=True) as client:
            code = base + "".join(calls)
            client.open(path, code)
            check(not [issue for issue in client.diagnostics(path) if issue["severity"] == 1], code)
            results = []
            for at in (code.index("auto sum"), code.index("as u64")):
                answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, at))
                assert answer
                display = hover_sections_text(answer).removesuffix("\n\nBuilt-in operator.")
                shown = display.count("if (")
                check(0 < shown <= HOVER_LIMITS["groups"] and len(display) <= HOVER_LIMITS["characters"]
                      and len(display.splitlines()) <= HOVER_LIMITS["lines"], display)
                check(display.endswith(f"... and {len(cases) - shown} more") and "Tags" not in display, display)
                results.append(display)
            if seen:
                check(seen == results, repr((seen, results)))
            seen = results

    # The middle byte really influences the result, but both compact edge
    # previews collide. An ambiguous condition cannot label either result.
    branch = 'void probe<u8[auto] Key>() { auto chosen = if (Key[32] == 65) 0u8 else 0u16; }\n'
    pair = [f'void call{i}() {{ probe<"{"é" * 16}{value}{"λ" * 16}">(); }}\n' for i, value in enumerate(("A", "B"))]
    with server(compiler, root, stdio=True) as client:
        client.open(path, branch)
        client.diagnostics(path)
        check(not hints(client, path, branch), "A speculative branch contributed an implicit conversion")
        code = branch + "".join(pair)
        client.edit(path, 2, code)
        check(not [issue for issue in client.diagnostics(path, 2) if issue["severity"] == 1], code)
        answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, code.index("auto chosen")))
        assert answer
        check(hover_sections_text(answer) == "... and 2 more", repr(answer))

        tail = branch.replace("Key[32]", "Key[64]")
        code = tail + "".join(f'void tail{i}() {{ probe<"{tags}{value}">(); }}\n' for i, value in enumerate(("A", "B")))
        client.edit(path, 3, code)
        check(not [issue for issue in client.diagnostics(path, 3) if issue["severity"] == 1], code)
        answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, code.index("auto chosen")))
        assert answer
        display = hover_sections_text(answer)
        check(display.count("if (") == 2 and "auto = u8" in display and "auto = u16" in display, display)
        for line in display.splitlines():
            condition = line.partition("Key = ")[2].removesuffix(")")
            check(condition.startswith("u8[65] [") and condition.endswith("]") and "..." in condition
                  and len(condition) <= HOVER_LIMITS["condition"], condition)

        names = [f"FillerParameterThatCannotBeProvedIrrelevant{i}" for i in range(24)]
        params = ", ".join(f"usize {name}" for name in names)
        oversized = branch.replace("u8[auto] Key", "u8[auto] Key, " + params)
        code = oversized + f'void invoke() {{ probe<"{tags}A", ' + ", ".join("0" for _ in names) + ">(); }\n"
        client.edit(path, 4, code)
        check(not [issue for issue in client.diagnostics(path, 4) if issue["severity"] == 1], code)
        answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, code.index("auto chosen")))
        assert answer
        check(hover_sections_text(answer) == "... and 1 more", repr(answer))

        equal = "void same<type T, usize N>(T x) { auto sum = x + x; }\nvoid invoke() { same<u8, 1>(1); same<u8, 2>(1); }\n"
        client.edit(path, 5, equal)
        check(not [issue for issue in client.diagnostics(path, 5) if issue["severity"] == 1], equal)
        answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(equal, equal.index("auto sum")))
        assert answer
        check(hover_sections_text(answer).splitlines() == [f"auto = u8 if (T = u8, N = {n})" for n in (1, 2)], repr(answer))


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
    with server(compiler, root, stdio=True) as client:
        for version, extra in enumerate(("", nonempty, empty, empty + inactive + nonempty, nonempty + inactive + empty, ""), 1):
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
                elif word == "len" and extra:
                    assert answer
                    display = hover_sections_text(answer)
                    check((f"{site} = 2 if (" in display) == (nonempty in extra), display)
                    check((f"{site} = 0 if (" in display) == (empty in extra or inactive in extra), display)
                    check(all(" if (" in line for line in display.splitlines()), display)
                    check(all("inputs:len" not in line.partition(" if (")[2] for line in display.splitlines()), display)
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
        version += 1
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


def trait_path_and_float_instances(compiler: Path, root: Path) -> None:
    path = root / "trait_path_and_float_instances.aoo"
    base = """trait Show { void put<type V>(self, V value); }
type One { trait Show { void put<type V>(self, V value) {} } }
type Two { trait Show { void put<type V>(self, V value) {} } }
void relay<Show R, type U>(R obj, U x) { Show:put(obj, x); obj.put(x); }
void direct(One obj, u32 x) { Show:put(obj, value := x); obj.put(x); }
type Alias<type T> = T;
void bits<type T>(T x) { Alias<T> via = x; auto n = via.toBits(); auto y = T:fromBits(n); auto inf = T:inf; auto nan = T:nan; }
type Custom { public u32 toBits(self) => 0; }
u32 custom<type T>(T val) => val.toBits();
"""
    first = "void f(One obj, f32 a, Custom c) { relay<One, u8>(obj, 2); bits<f32>(a); custom<Custom>(c); }\n"
    second = "void g(Two obj, f64 b) { relay<Two, u16>(obj, 3); bits<f64>(b); }\n"
    uri = path.as_uri()
    with server(compiler, root, capabilities=MARKDOWN, stdio=True) as client:
        previous: list[str] = []
        for version, extra in enumerate(("", first, second, first + second, second + first, ""), 1):
            code = base + extra
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            check(not (issues := client.diagnostics(path, version)), repr(issues))
            for text in ("Show:put(obj, x)", "obj.put(x)"):
                at = code.index(text) + text.index("put")
                check(definition(client, uri, code, at) == {"uri": uri, "range": span(code, code.index("put<"), "put")}, text)
                hover(client, uri, code, at, "put", "V = U")
            at = code.index("Show:put(obj, value") + len("Show:")
            hover(client, uri, code, at, "put", "V = u32")
            hover(client, uri, code, code.index("Alias<T> via"), "Alias", "Alias<T> = T")
            exact(client, path, code, "via = x", "via", ("(local) Alias<T> via", "Alias<T> = T"))
            if first in extra:
                at = code.index("val.toBits") + len("val.")
                hover(client, uri, code, at, "toBits", "u32 Custom:toBits(self) if (T = Custom)")
                check(definition(client, uri, code, at) == {"uri": uri, "range": span(code, code.index("toBits(self)"), "toBits")}, "custom member")
            got = []
            for text, word in (("via.toBits", "toBits"), ("T:fromBits", "fromBits"), ("T:inf", "inf"), ("T:nan", "nan")):
                at = code.index(text) + text.index(word)
                answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
                check(definition(client, uri, code, at) is None, text)
                if extra:
                    check(answer and answer["range"] == span(code, at, word), repr((text, answer)))
                    assert answer
                    display = hover_sections_text(answer)
                    if "bits<f32>" in extra:
                        check(f"f32:{word}" in display and "if (T = f32)" in display, repr((word, display)))
                    if "bits<f64>" in extra:
                        check(f"f64:{word}" in display and "if (T = f64)" in display, repr((word, display)))
                    got.append(display)
                else:
                    check(answer is None, repr((word, answer)))
            if version == 4:
                previous = got
            if version == 5:
                check(got == previous, repr((got, previous)))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    compiler = parser.parse_args(namespace=RunnerOptions()).executable.resolve()
    repository(compiler)
    with TemporaryDirectory(dir=compiler.parent) as directory:
        root = Path(directory)
        edits(compiler, root)
        members(compiler, root)
        trait_path_calls(compiler, root)
        boundaries(compiler, root)
        patterns_and_fields(compiler, root)
        reflection(compiler, root)
        generic_patterns(compiler, root)
        shared_bindings(compiler, root)
        requirements(compiler, root)
        incomplete_types(compiler, root)
        programs(compiler, root)
        top_level_visibility(compiler, root)
        headers(compiler, root)
        builtin_types(compiler, root)
        field_defaults(compiler, root)
        type_constructor_hovers(compiler, root)
        keyword_roles(compiler, root)
        documentation(compiler, root)
        documentation_program(compiler, root)
        standard_documentation(compiler, root)
        documentation_lists(compiler, root)
        operator_paths(compiler, root)
        destructors(compiler, root)
        declarations(compiler, root)
        instantiations(compiler, root)
        operators(compiler, root)
        operator_name_hovers(compiler, root)
        iteration_hovers(compiler, root)
        prefix_operator_hovers(compiler, root)
        comparison_operators(compiler, root)
        angle_brackets(compiler, root)
        colors(compiler, root)
        expression_hovers(compiler, root)
        literal_ranges(compiler, root)
        comptime_value_hovers(compiler, root)
        receiver_hovers(compiler, root)
        literal_contexts(compiler, root)
        generic_contexts(compiler, root)
        pack_colors(compiler, root)
        pack_hovers(compiler, root)
        control_labels(compiler, root)
        expansion_labels(compiler, root)
        comptime_mutability(compiler, root)
        type_aliases(compiler, root)
        alias_hover_relationships(compiler, root)
        closure_captures(compiler, root)
        dependent_members(compiler, root)
        uninstantiated_trait_methods(compiler, root)
        symbolic_generic_hovers(compiler, root)
        standard_forwarded_packs(compiler, root)
        observed_member_targets(compiler, root)
        mixed_instance_operators(compiler, root)
        instance_hover_budget(compiler, root)
        computed_packs(compiler, root)
        trait_path_and_float_instances(compiler, root)
        string_contexts(compiler, root)
        storage_grants(compiler, root)
        generic_subscripts(compiler, root)
        container_contexts(compiler)
        c_signatures(compiler, root)
        hover_sections(compiler, root)
        generic_reexport_hover(compiler, root)
        sticky_hover_bindings(compiler, root)
        inlay_hints(compiler, root)
        generic_inlay_hints(compiler, root)
        branch_inlay_hints(compiler, root)
        invariant_generic_hints(compiler, root)
        partial_instance_hints(compiler, root)
        inlay_refresh(compiler, root)
        standard_inlay_hints(compiler)
    print("passed definitions, semantic tokens, Markdown and plaintext hover, documentation, instances and operators")


if __name__ == "__main__":
    main()