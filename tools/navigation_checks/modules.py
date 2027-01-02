from __future__ import annotations

from pathlib import Path

from test_frontend import check
from lsp_checks.client import Message, server

from .support import Token, point, span, token_map, tokens, definition, hover, MARKDOWN, exact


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
        for word, kind in (("module:", "keyword"), ("private", "aooVisibility")):
            pos = point(code, code.rindex(word))
            check(semantic[pos["line"], pos["character"]] == Token(word.rstrip(":"), kind, False), repr(semantic))
        check(Token("public", "aooVisibility", False) in tokens(client, first.as_uri(), source), "missing public modifier")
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
                exact(client, path, code, snippet, "answer", "import i32 answer(~i32 value)",
                      documentation="See [`not_aoo`]." if text == updated else "", plaintext=True, prototype="(C) int answer(int value)")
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
                exact(client, path, code, snippet, word, translated, prototype="(C) " + original,
                      layout=(4, 4) if word == "Offset" else None)