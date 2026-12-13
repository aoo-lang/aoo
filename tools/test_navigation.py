"""Test definitions, hovers and decoded semantic tokens from aoo lsp."""

from __future__ import annotations

import argparse
import shutil
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import NamedTuple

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


def token_map(client: Client, uri: str, code: str) -> dict[tuple[int, int], Token]:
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
        result[line, column] = Token(text, kinds[kind], bool(flags & (1 << modifiers.index("declaration"))))
    return result


def tokens(client: Client, uri: str, code: str) -> list[Token]:
    return list(token_map(client, uri, code).values())


def definition(client: Client, uri: str, code: str, offset: int) -> Message | None:
    return client.request("textDocument/definition", textDocument={"uri": uri}, position=point(code, offset))


def hover(client: Client, uri: str, code: str, offset: int, word: str, signature: str) -> None:
    answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
    check(answer and answer["range"] == span(code, offset, word), f"{word}: {answer}")
    check(signature in answer["contents"]["value"], f"{signature}: {answer}")


def repository(compiler: Path) -> None:
    # Each use and destination is identified by a snippet containing the token.
    examples = ROOT / "examples"
    std = ROOT / "std"
    run = ROOT / "tools" / "run"
    trait = run / "trait_parameters.aoo"
    operators = run / "operator_paths.aoo"
    runtime = std / "targets" / "x86_64-windows-msvc" / "runtime.h"
    cases = [
        (examples / "alloc.aoo", "return obj", "obj", "variable", "T!* obj", "T!* obj", examples / "alloc.aoo"),
        (examples / "helloworld.aoo", 'println("Hello', "println", "function", "void println(u8[] text)", "void println", std / "io.aoo"),
        (examples / "json.aoo", "wrap(obj[i]", "wrap", "function", "wrap<type T>(T obj)", "wrap<type T>", examples / "json.aoo"),
        (examples / "parameters_and_pointers.aoo", "self.b", "b", "property", "(field) i32 A:b", "a, b", examples / "parameters_and_pointers.aoo"),
        (examples / "shared_ptr.aoo", "cb??->strongCount", "strongCount", "property", "(field) u64 ControlBlock<T>:strongCount", "u64 strongCount;", examples / "shared_ptr.aoo"),
        (examples / "shared_ptr.aoo", "return {cb =", "cb", "property", "(field) ControlBlock<T>!*? SharedPtr<T>:cb", "cb = void;", examples / "shared_ptr.aoo"),
        (examples / "trait_pointer.aoo", "->move", "move", "method", "void Move:move(self, u32 hours)", "void move(self, u32 hours);", examples / "trait_pointer.aoo"),
        (examples / "trait_pointer.aoo", "speed = 900", "speed", "property", "(field) u32 Plane:speed", "type Plane {\n    public u32 speed", examples / "trait_pointer.aoo"),
        (examples / "trait_pointer.aoo", "speed * hours", "speed", "property", "(field) u32 Car:speed", "type Car {\n    public u32 speed", examples / "trait_pointer.aoo"),
        (std / "io.aoo", "aoo_stdout()", "aoo_stdout", "function", "aoo_stdout(void)", "aoo_stdout(void)", runtime),
        (std / "iterator.aoo", "Yielded(Y)", "Y", "typeParameter", "type Y", "type Y", std / "iterator.aoo"),
        (std / "mem.aoo", "allocRaw(T", "allocRaw", "function", "allocRaw(usize size)", "void*? allocRaw", std / "mem.aoo"),
        (std / "std.aoo", "eprintln(message)", "eprintln", "function", "void eprintln", "void eprintln", std / "io.aoo"),
        (run / "unwrap_blocks.aoo", "Failed(d)", "Failed", "enumMember", "Failed(Digit)", "Failed(Digit)", run / "unwrap_blocks.aoo"),
        (trait, "base.add<N := 21>", "N", "parameter", "i32 N := 2", "add<i32 N", trait),
        (trait, "value.scaled(factor", "factor", "parameter", "i32 factor := 2", "scaled(self, i32 factor", trait),
        (trait, "x := 40", "x", "parameter", "i32 x := N", "i32 x := N", trait),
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
                check(Token("i", "variable", True) in items and Token("i", "variable", False) in items, repr(items))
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
        check(Token("n", "parameter", True) in items and Token("twice", "function", True) in items, repr(items))
        check(Token("数", "variable", False) in items and not any(t.text == "missing" for t in items), repr(items))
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
            check(Token(use, kind, False) in items and Token(target, kind, True) in items, repr(items))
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
        answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
        check(answer and answer["range"] == span(code, start, word), f"{use} at {offset}: {answer}")
        check(signature in answer["contents"]["value"], f"{signature}: {answer}")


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
            ("return abc", "abc", "i32 abc", "variable", "i32 abc"),
            ("+ foo()", "foo", "i32 foo", "function", "i32 foo()"),
            ("a.x", "a", "A a", "parameter", "A a"),
        ):
            check_use(client, path, code, marked, use, word, target, kind, signature)
        call = code.rindex("foo()")
        answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, call + 4))
        check(answer["range"] == span(code, call, "foo()") and answer["contents"]["value"] == "i32", repr(answer))
        incomplete = code.removesuffix("; }")
        client.edit(path, 2, incomplete)
        check_use(client, path, incomplete, token_map(client, uri, incomplete), "return abc", "abc", "i32 abc", "variable", "i32 abc")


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
            ("K :=", "K", "i32 K", "parameter", "i32 K"),
            ("n = first", "first", "i32 first", "property", "(field) i32 A:first"),
            ("~w.q", "q", "Q q", "property", "(field) Q W:q"),
            ("A:op-", "op-", "op-(self)", "operator", "i32 A:op-(self)"),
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
            for offset in (start, start + len(word)):
                answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
                check(answer and answer["range"] == span(code, start, word), f"{word}: {answer}")
                check(answer["contents"]["value"] == type_name, repr(answer))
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
            check_use(client, path, code, marked, use, "n", "A(n)", "variable", "i32")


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
                ("+ K", "K", "i32 K", "parameter"),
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
            check(answer["contents"]["value"] == "(local) auto f", repr(answer))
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
            hover(client, uri, code, code.rindex("get"), "get", "i32 answer()")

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
        hover(client, uri, code, code.rindex("get"), "get", "i32 answer()")
        check(definition(client, uri, code, code.rindex("get")) is None, "inline source has no file to jump to")
        check(Token("main", "function", True) in tokens(client, uri, code), "inline source replaced the open file")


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
                exact(client, path, code, snippet, "answer", "int answer(int value)", plaintext=True)
            if text == updated:
                check(client.request("textDocument/semanticTokens/full", textDocument={"uri": header.as_uri()}) is None, "header claimed")
                client.close(header)
        record = "/* 😺 */ typedef struct Pair { int left, right; } Pair;"
        client.open(header, record)
        code = ('import "C":Pair;\r\ni32 main() { i32 𐐀数 = 42; Pair pair {left = 0, right = 𐐀数}; '
                'return pair.right; }')
        client.edit(path, 2, code)
        items = tokens(client, path.as_uri(), code)
        check(Token("𐐀数", "variable", True) in items and Token("𐐀数", "variable", False) in items, repr(items))
        for field in ("left", "right"):
            actual = definition(client, path.as_uri(), code, code.rindex(field))
            check(actual == {"uri": header.as_uri(), "range": span(record, record.index(field), field)}, repr(actual))


MARKDOWN: Message = {"textDocument": {"hover": {"contentFormat": ["plaintext", "markdown"]}}}


def exact(client: Client, path: Path, code: str, snippet: str, word: str, declaration: str,
          documentation: str = "", *, plaintext: bool = False) -> None:
    offset = code.index(snippet) + snippet.index(word)
    answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset))
    value = declaration if plaintext else f"```aoo\n{declaration}\n```"
    if documentation:
        value += ("\n\n" if plaintext else "\n\n---\n\n") + documentation
    expected = {"kind": "plaintext" if plaintext else "markdown", "value": value}
    check(answer and answer["range"] == span(code, offset, word) and answer["contents"] == expected,
          f"{snippet} ({word}): {answer} != {expected}")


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
        exact(client, path, code, "sides = defaultSides", "defaultSides", "(global) u64 defaultSides",
              f"The number of sides that [`Polygon`]({path.as_uri()}#L19) starts with.")
        polygon = (f"A shape with straight sides. See [`Polygon:area`]({path.as_uri()}#L30) and "
                   f"[`std:io:print`]({(ROOT / 'std/io.aoo').as_uri()}#L5).\n\n# Examples\n\n"
                   "```aoo\nauto square = Polygon {sides = 4};\n```\n\n"
                   "This text is another paragraph of the documentation of `Polygon`.")
        for snippet in ("Polygon { // OK: The text", "Polygon { // OK: The documentation"):
            exact(client, path, code, snippet, "Polygon", "type Polygon", polygon)
        for name in ("x", "y"):
            exact(client, path, code, name + " = 0", name, f"(field) f64 Polygon:{name}", "The position of the center.")
        exact(client, path, code, "area(self)", "area", "f64 Polygon:area(self)",
              "This line is part of the text.\nThis line is part of the same text.")
        exact(client, path, code, "clear(self!)", "clear", "void Polygon:clear(self!)")
        exact(client, path, code, "show(self)", "show", "void Polygon:show(self)")
        exact(client, path, code, "tag = 0", "tag", "(field) u64 Polygon:tag")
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
            exact(client, app, code, snippet, "number", "i32 number()", "Returns a number. See `absent`.")
        issues = client.diagnostics(library, None)
        check(len(issues) == 2, repr(issues))
        for name, word in (("unknown-path", "absent"), ("unattached", "/// Unattached.")):
            check(any(d["severity"] == 2 and d["code"] == "doc." + name
                      and d["range"] == span(source, source.index(word), word) for d in issues), repr(issues))
        client.open(library, source)
        direct = client.diagnostics(library)
        check(direct == issues, repr(direct))
        exact(client, library, source, "number()", "number", "i32 number()", "Returns a number. See `absent`.")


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
    files = {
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
        for path, snippet, word in ((api, "geo:create", "create"),
                                    (app, "api:create", "create"), (app, "as build", "build"), (app, "build()", "build")):
            exact(client, path, files[path], snippet, word, "Point create()", f"Returns [`Point`]({a.as_uri()}#L4).")
        for path in (a, b):
            exact(client, path, files[path], "module geo", "geo", "module geo", "First module.\n\nSecond module.")
        exact(client, app, files[app], "as g", "g", "module geo", "First module.\n\nSecond module.")
        exact(client, app, files[app], "Point p", "Point", "type Point",
              f"First block. See [`Point:x`]({a.as_uri()}#L4).\n\nSecond block.")
        exact(client, app, files[app], "use()", "use", "void use()",
              f"[`g:Point:x`]({a.as_uri()}#L4) [`build`]({a.as_uri()}#L6) [`api:create`]({a.as_uri()}#L6)")
        exact(client, app, files[app], "Point p", "p", "(local) Point p")
        exact(client, app, files[app], "c = build", "c", "(local) auto c\nauto = Point")
        client.edit(a, 2, files[a].replace("Returns", "Creates"))
        exact(client, app, files[app], "build()", "build", "Point create()", f"Creates [`Point`]({a.as_uri()}#L4).")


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
            ("u64 limit", "limit", "(global) u64 limit"), ("Vec2 a", "Vec2", "type Vec2"),
            ("reset(self!)", "reset", "void Vec2:reset(self!)"), ("self.x", "self", "(view) Vec2! self"),
            ("self.x", "x", "(field) i32 Vec2:x"), ("Vec2:make()", "make", "Vec2 Vec2:make()"),
            ("type Box", "Box", "type Box<type T>"), ("type T", "T", "type T"),
            ("get(self)", "get", "T Box<T>:get(self)"), ("trait Read", "Read", "trait Read"),
            ("read(self)", "read", "i32 Read:read(self)"), ("enum Shape", "Shape", "enum Shape as u8"),
            ("Round(i32)", "Round", "(variant) Shape:Round(i32)"), ("filled(self)", "filled", "bool Shape:filled(self)"),
            ("total<u64", "total", "(comptime) u64 total<u64 N>"), ("u64 N", "N", "(comptime) u64 N"),
            ("take(~", "take", "void take(~i32 t, i64 n, i64! m)"), ("~i32 t", "t", "(local) ~i32 t"),
            ("i64 n", "n", "(view) i64 n"), ("i64! m", "m", "(view) i64! m"),
            ("Vec2 a", "a", "(local) Vec2 a"), ("c = a", "c", "(local) auto c\nauto = Vec2"),
            ("auto c", "auto", "auto = Vec2"), ("size = 2", "size", "(local) Size size\nSize = u64"),
            ("digit =", "digit", "(local) u8[1] digit"), ("arr =", "arr", "(local) i32[auto] arr\nauto = 3"),
            ("auto] arr", "auto", "auto = 3"), ("i in 0", "i", "(view) u8 i"),
            ("j++", "j", "(view) auto! j\nauto = u8"), ("=> v;", "v", "(view) auto v\nauto = i32"),
            ("=> w;", "w", "(view) auto! w\nauto = i32"), ("=> k;", "k", "(local) auto k\nauto = i32"),
            ("=> p;", "p", "(local) auto p\nauto = i32"),
        ):
            exact(client, path, code, snippet, word, signature)
        exact(client, path, code, "i32 count", "count", "(field) i32 Read:count", "A required field.")


def instantiations(compiler: Path, root: Path) -> None:
    path = root / "instances.aoo"
    source = ("T first<type T>(T a) { auto x = a; auto same = 1i32; return x; }\n"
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
            exact(client, path, code, "pick<i32", "pick", "T pick<type T, u64 N>(T a)\nT = i32\nN = 7")
            exact(client, path, code, "amount<5>", "amount", "(comptime) u64 amount<u64 N>\nN = 5")
            exact(client, path, code, "amount<5>;", "amount", "(comptime) u64 amount<u64 N>\nN = 5")
            lines = ""
            if count:
                exact(client, path, code, "first(1i32", "first", "T first<type T>(T a)\nT = i32")
                exact(client, path, code, "same =", "same", "(local) auto same\nauto = i32")
                lines = "auto = i32" if count == 1 else "\n".join(f"auto = {t} (T = {t})" for t in types[:5]) + "\n... and 2 more"
                exact(client, path, code, "auto x", "auto", lines)
            for snippet in ("x = a", "return x"):
                exact(client, path, code, snippet, "x", "(local) auto x" + ("\n" + lines if lines else ""))

        code = ("T gen<type T, u64 N := 2>(T a) { auto v = a; return v; }\n"
                "i32 x() => gen(1i32);\nu8 y() => gen(1u8);")
        client.edit(path, 5, code)
        issues = client.diagnostics(path, 5)
        check(not issues, repr(issues))
        for snippet in ("T a", "v = a"):
            exact(client, path, code, snippet, "a", "(view) T a\nT = i32\nT = u8")
        exact(client, path, code, "auto v", "auto", "auto = i32 (T = i32)\nauto = u8 (T = u8)")
        exact(client, path, code, "gen(1i32", "gen", "T gen<type T, u64 N := 2>(T a)\nT = i32\nN = 2")
        invalid = code.replace("N := 2", "N = 2")
        client.edit(path, 6, invalid)
        issues = client.diagnostics(path, 6)
        check([d["code"] for d in issues] == ["parse.default-marker"], repr(issues))
        exact(client, path, invalid, "T a", "a", "(view) T a\nT = i32\nT = u8")
        code = code.replace("gen(1u8)", "gen<u8, 3>(1u8)")
        client.edit(path, 7, code)
        issues = client.diagnostics(path, 7)
        check(not issues, repr(issues))
        exact(client, path, code, "T a", "a", "(view) T a\nT = i32 (N = 2)\nT = u8 (N = 3)")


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
}
void f(Num! a, Num b, i64! i, i64 j, u8 small, i32*? p) {
    if a { a += b; }
    for (i32! k = 0; b; k++) { break; }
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
        for snippet, word in (("if a", "if"), ("for (", "for"), ("!b", "!"), ("op if", "if")):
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
            ("as i64", "as", "Num:op i64(~self)"),
        ):
            exact(client, path, code, snippet, word, signature)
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


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    compiler = parser.parse_args(namespace=RunnerOptions()).executable.resolve()
    repository(compiler)
    with TemporaryDirectory(dir=compiler.parent) as directory:
        root = Path(directory)
        edits(compiler, root)
        members(compiler, root)
        boundaries(compiler, root)
        patterns_and_fields(compiler, root)
        reflection(compiler, root)
        generic_patterns(compiler, root)
        shared_bindings(compiler, root)
        requirements(compiler, root)
        incomplete_types(compiler, root)
        programs(compiler, root)
        headers(compiler, root)
        documentation(compiler, root)
        documentation_program(compiler, root)
        standard_documentation(compiler, root)
        documentation_lists(compiler, root)
        operator_paths(compiler, root)
        destructors(compiler, root)
        declarations(compiler, root)
        instantiations(compiler, root)
        operators(compiler, root)
    print("passed definitions, semantic tokens, Markdown and plaintext hover, documentation, instances and operators")


if __name__ == "__main__":
    main()