from __future__ import annotations
from pathlib import Path

import check_process
from navigation_checks.support import span
from test_frontend import ROOT, check

from .client import Message, server, units, compare


def compiler_modifier_positions(compiler: Path, root: Path) -> None:
    path = root / "modifier-positions.aoo"
    program: Message = {"name": "modifier-positions", "arguments": [path.name, "--no-std"]}
    incomplete = "void f(#) {}"
    extension = "void f(#v:x) {}"
    misplaced = 'u8 f(#build:flag("flag") u8 a) => a;'
    with server(compiler, root, [program]) as client:
        client.open(path, incomplete)
        items = client.diagnostics(path)
        check([(issue["code"], issue["range"]) for issue in items]
              == [("lex.compiler-identifier", span(incomplete, incomplete.index("#"), "#"))], repr(items))

        client.edit(path, 2, extension)
        items = client.diagnostics(path, 2)
        check([(issue["code"], issue["severity"], issue.get("tags"), issue["range"]) for issue in items]
              == [("parse.ignored-compiler-identifier", 2, [1], span(extension, extension.index("#"), "#v:x"))], repr(items))

        client.edit(path, 3, misplaced)
        items = client.diagnostics(path, 3)
        check([(issue["code"], issue["message"], issue["range"]) for issue in items] == [
            ("parse.compiler-declaration", "`#build:flag` is neither a type nor a modifier.",
             span(misplaced, misplaced.index("#"), "#build:flag")),
        ], repr(items))


def foreign_argument_edits(compiler: Path, root: Path) -> None:
    path = root / "foreign-arguments.aoo"
    program: Message = {"name": "foreign-arguments", "arguments": [path.name, "--no-std"]}
    declarations = "u8 kept() => 1;\nu8 use() => kept();"
    incomplete = "#v:text(\n" + declarations
    extension = '#v:text(\n    [ @class "(" ]\n    an "open quote\n)'
    complete = extension + "\n" + declarations
    with server(compiler, root, [program]) as client:
        client.open(path, incomplete)
        issues = client.diagnostics(path)
        check([(item["code"], item["severity"], item["range"]) for item in issues]
              == [("parse.compiler-modifier-brackets", 1, span(incomplete, incomplete.index("("), "("))], repr(issues))

        client.edit(path, 2, complete)
        issues = client.diagnostics(path, 2)
        check([(item["code"], item["severity"], item.get("tags"), item["range"]) for item in issues]
              == [("parse.ignored-compiler-identifier", 2, [1], span(complete, 0, extension))], repr(issues))
        for version, source in ((3, incomplete), (4, complete)):
            client.edit(path, version, source)
            client.diagnostics(path, version)
            use = span(source, source.rindex("kept"), "kept")["start"]
            resolved = client.request("textDocument/definition", textDocument={"uri": path.as_uri()}, position=use)
            check(resolved is not None and resolved["range"]["start"] == span(source, source.index("kept"), "kept")["start"], repr(resolved))


def empty_compiler_messages(compiler: Path, root: Path) -> None:
    path = root / "empty-messages.aoo"
    original = '#error("text");\nu8 probe() => 0;'
    edited = '#error("");\nu8 probe() => missing;'
    path.write_bytes(original.encode())
    program: Message = {"name": "empty-messages", "arguments": [path.name, "--no-std"]}
    with server(compiler, root, [program]) as client:
        client.open(path, original)
        initial = client.diagnostics(path)
        compare(compiler, path, initial, "--no-std")
        check([(issue["code"], issue["message"], issue["range"]) for issue in initial]
              == [("type.compiler-error", "text", span(original, 0, '#error("text")'))], repr(initial))

        path.write_bytes(edited.encode())
        client.edit(path, 2, edited)
        changed = client.diagnostics(path, 2)
        compare(compiler, path, changed, "--no-std")
        check(len(changed) == 2 and {issue["code"]: (issue["message"], issue["range"]) for issue in changed} == {
            "type.compiler-error": ("`#error` was reached.", span(edited, 0, '#error("")')),
            "type.unknown-name": ("No binding for `missing` in this context.",
                                  span(edited, edited.index("missing"), "missing")),
        }, repr(changed))

        client.edit(path, 3, original)
        check(client.diagnostics(path, 3) == initial, "Restoring the message kept stale diagnostics.")


def trait_variant_names(compiler: Path, root: Path) -> None:
    path = root / "trait-variants.aoo"
    source = (ROOT / "tools/run/variant_operands.aoo").read_text(encoding="utf-8")
    trait = source.split("type Impl", 1)[0]
    path.write_bytes(trait.encode())
    program: Message = {"name": "trait-variants", "arguments": [path.name, "--no-std"]}
    with server(compiler, root, [program]) as client:
        client.open(path, trait)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        client.edit(path, 2, source)
        issues = client.diagnostics(path, 2)
        check(not issues, repr(issues))


def value_if_blocks(compiler: Path, root: Path) -> None:
    path = root / "value-if.aoo"
    selected = "{ break 20; }"
    discarded = "break 10;"
    source = f"u8 global = if (false) {{ {discarded} }} else {selected};"
    path.write_bytes(source.encode())
    program: Message = {"name": "value-if", "arguments": [path.name, "--no-std"]}
    with server(compiler, root, [program]) as client:
        client.open(path, source)
        issues = client.diagnostics(path)
        compare(compiler, path, issues, "--no-std")
        check(len(issues) == 2, repr(issues))
        by_code = {issue["code"]: issue for issue in issues}
        for code, marked, severity in (("type.global-initializer", selected, 1), ("flow.unreachable", discarded, 2)):
            issue = by_code[code]
            start = source.index(marked)
            check(issue["severity"] == severity and issue["range"] == {
                "start": {"line": 0, "character": start},
                "end": {"line": 0, "character": start + len(marked)},
            }, repr(issue))
        check(by_code["flow.unreachable"].get("tags") == [1], repr(issues))
        client.edit(path, 2, source.replace(selected, "20"))
        check([issue["code"] for issue in client.diagnostics(path, 2)] == ["flow.unreachable"],
              "The diagnostic about the selected block survived the edit.")


def discarded_code(compiler: Path, root: Path) -> None:
    path = root / "discarded.aoo"
    source = '''if #build:flag("first") { u8 first = 1; }
else if #build:flag("second") { u8 second = 2; }
else { u8 third = 3; }
enum Choice { A, B }
void matched() { match Choice:A { A {} B { absent(); } }; }
i32 literal() { if false { return 10; } return 11; }
i32 target() { if #target:os == Windows { return 20; } return 21; }
i32 matchedExit() { match #target:os { Windows { return 22; } else {} }; return 23; }
i32 loop() { for (; #build:flag("absent");) { return 24; } return 25; }
i32 indexed() { if #build:option("mode")[0] == 119 { return 26; } return 27; }
i32 generic<type T>(T value) { if T == u8 { return 30; } else { return 31; } }
i32 main() => generic(1u8);
if false {} else {}
'''
    path.write_bytes(source.encode())
    args = [path.name, "--no-std", "--target", "x86_64-windows-msvc", "--warnings-as-errors", "--option", "mode=wide"]
    program: Message = {"name": "discarded", "arguments": args + ["--flag", "first"]}
    body = ("absent();", "return 21;", "return 23;", "return 24;", "return 27;")

    def check_ranges(items: list[Message], unused_branches: tuple[str, ...]) -> None:
        hints = [issue for issue in items if issue["code"] == "flow.discarded"]
        actual = sorted((item["range"]["start"]["line"], item["range"]["start"]["character"]) for item in hints)
        expected = [span(source, source.index(part), part) for part in unused_branches]
        check(actual == sorted((at["start"]["line"], at["start"]["character"]) for at in expected), repr(items))
        for item in hints:
            check(item["range"] in expected and item["severity"] == 4 and item["tags"] == [1]
                  and item["message"] == "This code isn't compiled in this program.", repr(items))
        warnings = [issue for issue in items if issue["code"] == "flow.unreachable"]
        check(len(warnings) == 1 and warnings[0]["range"] == span(source, source.index("return 10;"), "return 10;")
              and warnings[0]["severity"] == 2 and warnings[0]["tags"] == [1], repr(items))

    with server(compiler, root, [program], discarded=True) as client:
        client.open(path, source)
        check_ranges(client.diagnostics(path), ("u8 second = 2;", "u8 third = 3;", *body))
        program["arguments"] = args + ["--flag", "second"]
        client.send("workspace/didChangeConfiguration", {"settings": {"aoo": {"programs": [program]}}})
        check_ranges(client.diagnostics(path), ("u8 first = 1;", "u8 third = 3;", *body))


def unreachable(compiler: Path, root: Path) -> None:
    path = root / "flow.aoo"
    code = "bool f() {\n    return true;\n    u8 testConstant = 123;\n    testConstant = 1;\n    nonExistent = 123;\n}"
    path.write_bytes(code.encode())
    program: Message = {"name": "flow", "arguments": [path.name, "--no-std"]}
    with server(compiler, root, [program]) as client:
        client.open(path, code)
        items = client.diagnostics(path)
        compare(compiler, path, items, "--no-std")
        check([d["code"] for d in items] == ["flow.unreachable", "type.unknown-name", "own.immutable"], repr(items))
        warning, unknown, immutable = items
        check(warning["severity"] == 2 and warning["tags"] == [1] and warning["range"] == {
            "start": {"line": 2, "character": 4}, "end": {"line": 4, "character": len("    nonExistent = 123;")},
        }, repr(warning))
        check(unknown["range"]["start"]["line"] == 4 and immutable["range"]["start"]["line"] == 3
              and all(d["severity"] == 1 and "tags" not in d for d in (unknown, immutable)), repr(items))
        client.edit(path, 2, "bool f() { return true; u8 x = 1; }")
        items = client.diagnostics(path, 2)
        check([d["code"] for d in items] == ["flow.unreachable"], repr(items))
        client.edit(path, 3, "bool f() { u8 x = 1; return true; }")
        check(not client.diagnostics(path, 3), "unreachable warning survived a corrected return")

        for version, (source, discarded, condition) in enumerate((
            ("/* 😀 */ i32 a() { if 1 == 3 { return 1; } else for {} }", "return 1;", "false"),
            ("i32 a() { if true { for {} } else { missing(); } }", "missing();", "true"),
            ("i32 a() { for (; false; ) { return 1; } for {} }", "return 1;", "false"),
        ), 4):
            path.write_bytes(source.encode())
            client.edit(path, version, source)
            items = client.diagnostics(path, version)
            compare(compiler, path, items, "--no-std")
            check(len(items) == 2, repr(items))
            for item, code, text in zip(items, ("flow.never-returns", "flow.unreachable"), ("i32", discarded)):
                column = units(source[:source.index(text)])
                check(item["severity"] == 2 and item["code"] == code and item["range"] == {
                    "start": {"line": 0, "character": column}, "end": {"line": 0, "character": column + units(text)},
                }, repr(item))
            check("tags" not in items[0] and items[1]["tags"] == [1]
                  and items[1]["message"] == f"Unreachable code. The condition is always {condition}.", repr(items))
        source = "i32 a(bool b) { if b { return 1; } else for {} }"
        client.edit(path, 7, source)
        check(not client.diagnostics(path, 7), "constant-condition diagnostics survived an edit")


def generic_bodies(compiler: Path, root: Path) -> None:
    path = root / "generic.aoo"
    body = "void f<type T>(T x) {\n    return;\n    u8 n = 123;\n    n = 1;\n    nonExistent = 123;\n}"
    path.write_bytes(body.encode())
    with server(compiler, root, [{"name": "generic", "arguments": [path.name, "--no-std"]}]) as client:
        client.open(path, body)
        items = client.diagnostics(path)
        compare(compiler, path, items, "--no-std")
        check([d["code"] for d in items] == ["flow.unreachable", "type.unknown-name", "own.immutable"], repr(items))
        check(items[0]["tags"] == [1] and items[0]["severity"] == 2, repr(items))
        client.edit(path, 2, body + "\nvoid g() { f(1u8); f(1u16); }")
        check(client.diagnostics(path, 2) == items, "instances duplicated or changed definition diagnostics")
        guarded = "void f<type T>(T x) { if T == u8 { missing(); } }"
        client.edit(path, 3, guarded + "\nvoid g() { f(1u16); }")
        check(not client.diagnostics(path, 3), "diagnosed a discarded branch")
        client.edit(path, 4, guarded + "\nvoid g() { f(1u8); f(1u16); }")
        errors = client.diagnostics(path, 4)
        check(len(errors) == 1 and errors[0]["code"] == "type.unknown-name"
              and "f<u8>" in errors[0]["message"] and errors[0]["relatedInformation"], repr(errors))
        client.edit(path, 5, guarded)
        check(not client.diagnostics(path, 5), "instance error survived removal of its call")
        write = "void set<type T>(T* p) { *p = 1; }"
        client.edit(path, 6, write + "\nvoid g(u8!* p) { set(p); }")
        check(not client.diagnostics(path, 6), "mutable pointee rejected")
        client.edit(path, 7, write + "\nvoid g(u8* p, u16* q) { set(p); set(q); }")
        errors = client.diagnostics(path, 7)
        check([e["code"] for e in errors] == ["own.immutable", "own.immutable"], repr(errors))
        for error, argument in zip(errors, ("u8", "u16")):
            check(f"set<{argument}>" in error["message"] and "``" not in error["message"], repr(error))
            check(error["relatedInformation"][0]["location"]["range"]["start"]["line"] == 1, repr(error))

        enum = "enum E { Red }\nvoid f<type T>(T x) { u8 n = Red; }"
        client.edit(path, 8, enum)
        items = client.diagnostics(path, 8)
        start = enum.splitlines()[1].index("Red")
        check(len(items) == 1 and items[0]["code"] == "type.unknown-name" and items[0]["range"] == {
            "start": {"line": 1, "character": start}, "end": {"line": 1, "character": start + 3},
        }, repr(items))
        calls = "\nvoid g() { f(1u8); f(true); }"
        client.edit(path, 9, enum + calls)
        check(client.diagnostics(path, 9) == items, "adding instances changed the enum diagnostic")
        client.edit(path, 10, enum.replace("u8 n", "E n") + calls)
        check(not client.diagnostics(path, 10), "the enum diagnostic survived adding the expected type")
        branch = "void f<type T>(T x, bool b) { if b {} else if true {} else { missing(); } }"
        client.edit(path, 11, branch + "\nvoid g() { f(1u8, true); f(1u16, false); }")
        items = client.diagnostics(path, 11)
        start = branch.index("missing")
        check(len(items) == 1 and items[0]["code"] == "type.unknown-name" and items[0]["range"] == {
            "start": {"line": 0, "character": start}, "end": {"line": 0, "character": start + len("missing")},
        }, repr(items))
        client.edit(path, 12, branch)
        check(client.diagnostics(path, 12) == items, "removing instances changed the runtime branch diagnostic")
        disabled = "void f<type T>(T x) if (1 == 2) { missing(); }"
        client.edit(path, 13, disabled + "\nvoid g() { f(1u8); }")
        items = client.diagnostics(path, 13)
        check(len(items) == 1 and items[0]["code"] == "type.declaration-condition"
              and items[0]["range"]["start"] == {"line": 1, "character": 11}, repr(items))
        client.edit(path, 14, disabled)
        check(not client.diagnostics(path, 14), "the declaration-condition diagnostic survived removing its call")

        args = "enum E { Red } void use(E color, u8 n) {}\nvoid f<type T>() { use(color:=Red,n:=Red); }"
        client.edit(path, 15, args + "\nvoid g() { f<u8>(); f<u16>(); }")
        items = client.diagnostics(path, 15)
        start = args.splitlines()[1].rindex("Red")
        check(len(items) == 1 and items[0]["code"] == "type.unknown-name" and items[0]["range"] == {
            "start": {"line": 1, "character": start}, "end": {"line": 1, "character": start + 3},
        }, repr(items))
        client.edit(path, 16, args.replace("n:=Red", "n:=1"))
        check(not client.diagnostics(path, 16), "argument diagnostic survived fixing the argument and removing calls")


def structured_diagnostics(compiler: Path, root: Path) -> None:
    app = root / "diagnostics.aoo"
    header = root / "release.h"
    declaration = "/* 中文😺 */ void release(void *p);"
    header.write_bytes(declaration.encode())
    function = "void free<type T>(T!* p) { release(p); }"
    caller = "void test(u8!* p) { free(p); }"
    source = f'import "C":release;\n{function}\n{caller}'
    app.write_bytes(source.encode())
    flags = ["--no-std", str(header)]
    program: Message = {"name": "diagnostics", "arguments": [app.name, *flags]}
    with server(compiler, root, [program]) as client:
        client.open(app, source)
        items = client.diagnostics(app)
        compare(compiler, app, items, *flags)
        check(len(items) == 1 and items[0]["code"] == "type.c-argument", repr(items))
        error = items[0]
        check(error["message"] == "Expected `void*?`, got `u8!*`.\nIn `free<u8>`.", repr(error))
        check(error["range"]["start"] == {"line": 1, "character": function.index("p);")}, repr(error))
        notes = {note["message"]: note["location"] for note in error["relatedInformation"]}
        check(set(notes) == {"C declaration", "Instantiated here"} and len(error["relatedInformation"]) == 2, repr(notes))
        check(notes["C declaration"]["uri"] == header.as_uri() and notes["C declaration"]["range"]["start"]
              == {"line": 0, "character": units(declaration.split("release")[0])}, repr(notes))
        check(notes["Instantiated here"]["uri"] == app.as_uri() and notes["Instantiated here"]["range"]["start"]
              == {"line": 2, "character": caller.index("free")}, repr(notes))
        client.edit(app, 2, source.replace("release(p)", "release(p as void*)"))
        check(not client.diagnostics(app, 2), "C argument diagnostic survived a valid conversion")

        nested = "type Box<type T> { public T item; }\nBox<Box<i32>> convert(Box<Box<u32>> value) => value;"
        client.edit(app, 3, nested)
        items = client.diagnostics(app, 3)
        check(len(items) == 1 and items[0]["message"] ==
              "Type mismatch.\n  Expected: `Box<Box<i32>>`\n  Got:      `Box<Box<u32>>`", repr(items))
        condition = "type B<type T> if T:type:size <= 4 {} type Bad = B<u64>;"
        client.edit(app, 4, condition)
        items = client.diagnostics(app, 4)
        check(len(items) == 1 and items[0]["code"] == "type.declaration-condition", repr(items))
        note, = items[0]["relatedInformation"]
        check(note["message"] == "Declaration condition `T:type:size <= 4`" and note["location"]["uri"] == app.as_uri()
              and note["location"]["range"]["start"]["character"] == condition.index("T:type:"), repr(note))
        client.edit(app, 5, "u8 number = 012;")
        items = client.diagnostics(app, 5)
        check(len(items) == 1 and items[0]["message"].endswith("\nhelp: Use `0o` for an octal literal."), repr(items))

    result = check_process.run([compiler, "--emit", "types", app, *flags], capture_output=True, timeout=20)
    text = result.stderr.decode()
    check(result.returncode == 1 and f"note: C declaration at {header}:1:" in text and "1 | " + declaration in text
          and f"note: Instantiated here at {app}:3:" in text and "3 | " + caller in text, text)


def type_alias_recovery(compiler: Path, root: Path) -> None:
    path = root / "alias_edit.aoo"
    good = "type ID<type T> = T; i32 main() { ID<i32> x = 42; return x; }"
    with server(compiler, root) as client:
        client.open(path, good)
        check(not client.diagnostics(path), "initial alias did not expand")
        client.edit(path, 2, good.replace("= T;", "= ID<T*>;"))
        items = client.diagnostics(path, 2)
        check([item["code"] for item in items] == ["type.declaration-cycle"], repr(items))
        client.edit(path, 3, good)
        check(not client.diagnostics(path, 3), "alias cycle survived correction")


def trait_query_recovery(compiler: Path, root: Path) -> None:
    path = root / "query_edit.aoo"
    complete = "type Map<type T> {}\nbool okay() => Map in Map<u8>;\nbool broken() => Map in Map<u16>;"
    partial = complete.removesuffix(" Map<u16>;")
    with server(compiler, root) as client:
        client.open(path, complete)
        check(not client.diagnostics(path), "initial queries should be valid")
        where = {"textDocument": {"uri": path.as_uri()}, "position": {"line": 1, "character": 19}}
        before = client.request("textDocument/hover", **where)
        check(before and "= true" in repr(before), repr(before))
        client.edit(path, 2, partial)
        check(bool(client.diagnostics(path, 2)), "missing diagnostic for incomplete query")
        check(client.request("textDocument/hover", **where) == before, "incomplete query affected a separate hover")
        bad = complete.replace("Map in Map<u16>", "Map in Map")
        client.edit(path, 3, bad)
        check([item["code"] for item in client.diagnostics(path, 3)] == ["type.deduction-missing"], "wrong query diagnostic")
        check(client.request("textDocument/hover", textDocument={"uri": path.as_uri()},
                             position={"line": 2, "character": 21}) is None, "an erroneous query has a result hover")
        client.edit(path, 4, complete)
        check(not client.diagnostics(path, 4), "query did not recover after completion")


def dependent_type_recovery(compiler: Path, root: Path) -> None:
    path = root / "dependent_edit.aoo"
    header = ("type Elem<type T> = T:type:ElementType;\n"
              "void put<type T>(Elem<T> x, T data) {}\n")
    zero = header + "i32 main() { return 0; }"
    one = header + "i32 main() { u8[2] data = [1, 2]; put(1u8, data); return 0; }"
    bad = header + "i32 main() { u8[2] data = [1, 2]; put(false, data); put(missing, data); return 0; }"
    two = header + "i32 main() { u16[2] b = [1, 2]; put(1u16, b); u8[2] a = [1, 2]; put(1u8, a); return 0; }"
    with server(compiler, root) as client:
        client.open(path, zero)
        check(not client.diagnostics(path), "a symbolic declaration needs no concrete result")
        client.edit(path, 2, one)
        check(not client.diagnostics(path, 2), "the first instance must infer the element")
        client.edit(path, 3, bad)
        actual = client.diagnostics(path, 3)
        check(sorted(item["code"] for item in actual) == ["type.mismatch", "type.unknown-name"], repr(actual))
        path.write_bytes(bad.encode())
        compare(compiler, path, actual, "--no-std")
        client.edit(path, 4, two)
        check(not client.diagnostics(path, 4), "instances should retain their separate element types")
        client.edit(path, 5, zero)
        check(not client.diagnostics(path, 5), "removing all instances must remove their diagnostics")