from __future__ import annotations

from pathlib import Path

from lsp_checks.client import Message, server
from test_frontend import check

from .inlays import hints
from .support import MARKDOWN, hover, point, span, token_map


def type_tokens(compiler: Path, root: Path) -> None:
    path = root / "type_tokens.aoo"
    colors = root / "colors.aoo"
    exports = "module colors; export u8 name = 0; export u8 visible = 1;"
    colors.write_text(exports, encoding="utf-8")
    code = """import colors:{name as void, *};
export colors:{name as void, *};
trait Show {}
trait Both {}
type Item<type T> {}
type int = i32;
type Pair { public u8 first; public u8 second; }
type Grouped = (u32~>void)*;
type Combined = (Show & Both)*;
type Parts {
    []void() field;
    [u64!]u64(u64) owned;
    [](u64(u64))(u8) nested;
}
u64 identity(u64 x) => x;
[]int(~void*?) callback([]int(~void*?) incoming) => incoming;
void take(void*? argument) {}
void defaults(u8 argument := 7) {}
type PointerField { public u8*? target; }
void uses(u64(u64) f, u64 input, u64 a, u64 b, u64 c, u8[] values, Pair pair) {
    u64 x = input;
    auto y = f(x);
    u64 arithmetic = (a + b) * c;
    auto lambda = [] u64 (u64 n) => n;
    u64(u64) casted = identity as u64(u64);
    u64(u64) contextual = identity as auto;
    Item<void> unit = Item<void> {};
    Item<u64(u64)> typed = Item<u64(u64)> {};
    void*? value = void;
    take(void);
    void*? ptr = void;
    u8[auto] bytes = [1u8];
    for void in values {}
    auto [void,second] = pair;
    PointerField literal = {target = void};
    defaults(auto);
}
usize size() => (u64(u64)):type:size;
type Copy { dup = auto; }
type Move { dup = void; }
u8*? defaulted(u8*? input) {
    u8* found = input else return auto;
    return found;
}"""
    path.write_text(code, encoding="utf-8")
    program: Message = {"name": "type token contexts", "arguments": [path.name, colors.name, "--no-std"]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, code)
        check(not (issues := client.diagnostics(path)), repr(issues))
        uri = path.as_uri()
        marked = token_map(client, uri, code)

        def expect(fragment: str, punctuation: str, kind: str | None) -> None:
            start = code.index(fragment)
            for index, char in enumerate(fragment):
                if char not in punctuation:
                    continue
                at = point(code, start + index)
                token = marked.get((at["line"], at["character"]))
                check((token is None if kind is None else token is not None and token.text == char and token.kind == kind),
                      repr((fragment, char, token)))

        def word(fragment: str, name: str, kind: str) -> None:
            at = point(code, code.index(fragment) + fragment.rindex(name))
            token = marked.get((at["line"], at["character"]))
            check(token is not None and token.text == name and token.kind == kind, repr((fragment, name, token)))

        for fragment in (
            "(u32~>void)*", "(Show & Both)*", "[]void() field", "[u64!]u64(u64) owned",
            "[](u64(u64))(u8) nested", "[]int(~void*?) callback", "[]int(~void*?) incoming",
            "u64(u64) f", "u64(u64) casted", "as u64(u64)", "(u64(u64)):type:size", "Item<u64(u64)>",
        ):
            expect(fragment, "()&", "type")
        for fragment in ("f(x)", "(a + b) * c", "identity(u64 x)", "[] u64 (u64 n) =>"):
            expect(fragment, "()", None)
        for fragment, name in (
            ("else return auto", "auto"), ("u8[auto]", "auto"), ("for void in", "void"),
            ("import colors:{name as void", "void"), ("export colors:{name as void", "void"),
            ("auto [void,second]", "void"), ("dup = auto", "auto"), ("dup = void", "void"),
            ("value = void", "void"), ("take(void)", "void"), ("ptr = void", "void"),
            ("target = void", "void"), ("defaults(auto)", "auto"),
        ):
            word(fragment, name, "aooLiteral")
        for fragment, name in (("auto y", "auto"), ("as auto", "auto"), ("void take", "void"), ("Item<void>", "void")):
            word(fragment, name, "type")


def empty_fold_navigation(compiler: Path, root: Path) -> None:
    path = root / "empty_fold_navigation.aoo"
    empty = """bool all(bool... values) => ...&&(values);
bool any(bool... values) => ...||(values);
void exercise() {
    auto every = all();
    auto some = any();
}"""
    populated = empty.replace("all();", "all(true, false);").replace("any();", "any(false);")
    with server(compiler, root, capabilities=MARKDOWN) as client:
        uri = path.as_uri()
        client.open(path, empty)
        for version, (code, all_args, any_args, all_count, any_count) in enumerate(
            ((empty, "", "", 0, 0), (populated, "true, false", "false", 2, 1), (empty, "", "", 0, 0)), 1
        ):
            if version > 1:
                client.edit(path, version, code)
            check(not (issues := client.diagnostics(path, version)), repr(issues))
            for local, function, arguments, count, fold in (
                ("every", "all", all_args, all_count, "...&&(values)"),
                ("some", "any", any_args, any_count, "...||(values)"),
            ):
                expression = f"{function}({arguments})"
                hover(client, uri, code, code.index(local), local, "auto = bool")
                hover(client, uri, code, code.index(expression), function, f"values:len = {count}")
                for snippet in (expression, fold):
                    check(hints(client, path, code, span(code, code.index(snippet), snippet)) == [], snippet)