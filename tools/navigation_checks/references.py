from __future__ import annotations

from pathlib import Path

from test_frontend import ROOT, check
from lsp_checks.client import Message, server
from lsp_checks.project_queries import refused

from .support import Token, point, span, token_map, tokens, definition, hover_text, hover, check_use, exact, MARKDOWN, memory_without_shared_ptr, shared_ptr_program


def repository(compiler: Path) -> None:
    # Each use and destination is identified by a snippet containing the token.
    examples = ROOT / "tests" / "examples"
    std = ROOT / "std"
    run = ROOT / "tools" / "run"
    trait = run / "trait_parameters.aoo"
    operators = run / "operator_paths.aoo"
    runtime = std / "targets" / "x86_64-windows-msvc" / "runtime.h"
    console = runtime.with_name("console.aoo")
    output = std / "io" / "print.aoo"
    cases = [
        (std / "memory.aoo", "return obj", "obj", "aooConstant", "T!* obj", "T!* obj", std / "memory.aoo"),
        (examples / "helloworld.aoo", 'println("Hello', "println", "function", "void std:io:println<u8[auto]... Pieces, Printable... Ts>(Ts... args)", "void println", output),
        (examples / "json.aoo", "shipment.total()", "total", "method", "u32 Shipment:total(self)", "u32 total", examples / "json.aoo"),
        (examples / "parameters_and_pointers.aoo", "self.b", "b", "property", "(field) i32 A:b", "a, b", examples / "parameters_and_pointers.aoo"),
        (examples / "shared_ptr.aoo", "cb??->strongCount", "strongCount", "property", "(field) u64 ControlBlock<T>:strongCount", "u64 strongCount;", examples / "shared_ptr.aoo"),
        (examples / "shared_ptr.aoo", "return {cb =", "cb", "property", "(field) ControlBlock<T>!*? SharedPtr<T>:cb", "cb = void;", examples / "shared_ptr.aoo"),
        (examples / "trait_pointer.aoo", "->move", "move", "method", "void Move:move(self, u32 hours)", "void move(self, u32 hours);", examples / "trait_pointer.aoo"),
        (examples / "trait_pointer.aoo", "speed = 900", "speed", "property", "(field) u32 Plane:speed", "type Plane {\n    public u32 speed", examples / "trait_pointer.aoo"),
        (examples / "trait_pointer.aoo", "speed * hours", "speed", "property", "(field) u32 Car:speed", "type Car {\n    public u32 speed", examples / "trait_pointer.aoo"),
        (console, "WriteConsoleW(handle", "WriteConsoleW", "function", "WriteConsoleW(", "int __stdcall WriteConsoleW(", runtime),
        (std / "iterator.aoo", "Yielded(Y)", "Y", "typeParameter", "type Y", "type Y", std / "iterator.aoo"),
        (std / "memory.aoo", "allocRaw(T", "allocRaw", "function", "allocRaw(usize size)", "void*? allocRaw", std / "memory.aoo"),
        (std / "std.aoo", "eprintln(message)", "eprintln", "function", "void std:io:eprintln", "void eprintln", output),
        (std / "text/string.aoo", "Array<u8> bytes;", "Array", "struct", "import type std:container:Array<type T>", "type Array<", std / "container/array.aoo"),
        (run / "unwrap_blocks.aoo", "Failed(d)", "Failed", "enumMember", "Failed(Digit)", "Failed(Digit)", run / "unwrap_blocks.aoo"),
        (trait, "base.add<N := 21>", "N", "aooConstant", "i32 N := 2", "add<i32 N", trait),
        (trait, "value.scaled(factor", "factor", "aooConstant", "i32 factor := 2", "scaled(self, i32 factor", trait),
        (trait, "x := 40", "x", "aooConstant", "i32 x := N", "i32 x := N", trait),
        (operators, "op+<V :=", "V", "typeParameter", "type V", "op+<type V>(self", operators),
        (operators, "op+<U :=", "U", "typeParameter", "type U", "op+<type U>", operators),
    ]
    shared = examples / "shared_ptr.aoo"
    separate = [row for row in cases if row[0] == shared]
    ordinary = [row for row in cases if row[0] != shared]
    for group, programs in ((ordinary, None), (separate, [shared_ptr_program(ROOT)])):
        with server(compiler, ROOT, programs) as client:
            check(client.capabilities["definitionProvider"] and client.capabilities["hoverProvider"], repr(client.capabilities))
            for path in sorted({row[0] for row in group}):
                code = path.read_text("utf-8-sig")
                uri = path.as_uri()
                client.open(path, code)
                marked = token_map(client, uri, code)
                items = list(marked.values())
                for source, use, word, kind, signature, site, dest in group:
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


def compiler_identifiers(compiler: Path, root: Path) -> None:
    path = root / "compiler_identifiers.aoo"
    source = (
        'type OS = #target:Os;\n'
        'type CPU = #target:Arch;\n'
        'type Library = #target:CLibrary;\n'
        'OS os = #target:os; CPU arch = #target:arch; Library libc = #target:c_library;\n'
        'bool flag = #build:flag("trace");\n'
        'u8[] option = #build:option("trace");\n'
        'u8 wrap(u8 n) => #arith:wrapping(n + 1);\n'
        'void unused<type T>() { #error("message"); #error_if(false); }\n'
        'void typed(u8 datum) { #error_if(false, type(datum)); #error_if(false, f"{type(datum)}"); }\n'
    )
    members = (
        ('#target:os;', 'os', '#target:Os #target:os\n#target:os = Windows', 'The target operating system.'),
        ('#target:arch;', 'arch', '#target:Arch #target:arch\n#target:arch = X86_64', 'The target processor architecture.'),
        ('#target:c_library;', 'c_library', '#target:CLibrary #target:c_library\n#target:c_library = Ucrt', 'The target C library.'),
        ('#target:Os;', 'Os', 'enum #target:Os', 'The enum of target operating systems.'),
        ('#target:Arch;', 'Arch', 'enum #target:Arch', 'The enum of target processor architectures.'),
        ('#target:CLibrary;', 'CLibrary', 'enum #target:CLibrary', 'The enum of target C libraries.'),
        ('#build:flag(', 'flag', 'bool #build:flag(name)', '`#build:flag(name)` is a compile-time known `bool` that tells whether the build sets the flag `name`.'),
        ('#build:option(', 'option', 'u8[] #build:option(name)', '`#build:option(name)` is the text that the build gives to the option `name`.'),
        ('#arith:wrapping(', 'wrapping', 'type(expr) #arith:wrapping(expr)',
         'Evaluates the argument with wrapping arithmetic for every wrappable operation.'),
        ('#error(', '#error', '^ #error(pieces...)', 'Reports a compile error with a message supplied by the program.'),
        ('#error_if(', '#error_if', 'void #error_if(condition, pieces...)', 'Reports a compile error if the condition is `true`.'),
    )
    path.write_text(source, encoding="utf8")
    program = {"name": "compiler identifiers", "arguments": ["--no-std", "--target", "x86_64-windows-msvc", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN, stdio=True) as client:
        client.open(path, source)
        check(not client.diagnostics(path, 1), source)
        for snippet, token, display, docs in members:
            exact(client, path, source, snippet, token, display, docs)
        exact(client, path, source, "#target:Os;", "#target", "module #target",
              "Describes the platform that the program is compiled for.")
        exact(client, path, source, "#arith:wrapping(", "#arith", "module #arith")
        exact(client, path, source, "#build:flag(", "#build", "module #build")
        parameter = source.index('u8 datum') + len('u8 ')
        first = source.index('type(datum)') + len('type(')
        second = source.rindex('type(datum)') + len('type(')
        for offset in (first, second):
            hover(client, path.as_uri(), source, offset, 'datum', '(view) u8 datum')
            check(definition(client, path.as_uri(), source, offset) == {
                'uri': path.as_uri(), 'range': span(source, parameter, 'datum'),
            }, 'The message type must refer to its parameter')
        source += '#error_if(1 == 1);\n#error(f"caught {3} errors");\n'
        client.edit(path, 2, source)
        diagnostics = client.diagnostics(path, 2)
        check([(d["code"], d["message"], d["range"]) for d in diagnostics] == [
            ("type.compiler-error", "The condition `1 == 1` is true.",
             span(source, source.index("#error_if(1"), "#error_if(1 == 1)")),
            ("type.compiler-error", "caught 3 errors",
             span(source, source.index('#error(f"'), '#error(f"caught {3} errors")')),
        ] and not any(d.get("relatedInformation") for d in diagnostics), repr(diagnostics))


def enum_body_order_navigation(compiler: Path, root: Path) -> None:
    path = root / "enum_order.aoo"
    source = """enum Choice {
    dup = auto;
    First(u8), Second
    bool isSecond(self) {
        return self == Second;
    }
}
"""
    moved = source.replace("    dup = auto;\n    First(u8), Second", "    First(u8), Second\n    dup = auto;")
    path.write_text(source, encoding="utf-8")
    document = {"textDocument": {"uri": path.as_uri()}}

    def outline(items: list[Message]) -> list[tuple[str, int, list]]:
        return [(item["name"], item["kind"], outline(item.get("children", []))) for item in items]

    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, source)
        observed = []
        for version, code in ((1, source), (2, moved)):
            if version != 1:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            marked = token_map(client, path.as_uri(), code)
            headers = []
            for name, kind in (("First", "enumMember"), ("Second", "enumMember"), ("isSecond", "method")):
                position = point(code, code.index(name))
                token = marked[position["line"], position["character"]]
                check(token == Token(name, kind, True), repr(token))
                reply = client.request("textDocument/hover", **document, position=position)
                check(reply and name in hover_text(reply), (name, reply))
                headers.append(hover_text(reply))
            symbols = outline(client.request("textDocument/documentSymbol", **document))
            check(symbols == [("Choice", 10, [("First", 22, []), ("Second", 22, []), ("isSecond", 6, [])])], repr(symbols))
            folds = client.request("textDocument/foldingRange", **document)
            check(len(folds) >= 2, repr(folds))
            observed.append((headers, symbols, folds))
        check(observed[0] == observed[1], repr(observed))


def target_enum_navigation(compiler: Path, root: Path) -> None:
    path = root / "platform.aoo"
    source = """if #target:os == Windows { u8 page() => 1; }
#target:Os current() => #target:Os:Windows;
bool testOs() => #target:os == Windows;
bool testLibrary() => #target:c_library == Ucrt;
u8 select(#target:Os o) => match o { Windows => 1; Linux => 2; };
#target:Arch arch = #target:arch;
#target:CLibrary library = #target:c_library;
auto targetTag = #target:c_library:enum:tag_of(#target:c_library);
auto targetCount = #target:Os:enum:variants:len;
enum Ordinary { One, Two }
Ordinary a = One;
auto ordinaryTag = a:enum:tag_of(a);
auto ordinaryCount = Ordinary:enum:variants:len;
bool flag = #build:flag("trace");
u8[] option = #build:option("trace");
u8 wrapping(u8 x) => #arith:wrapping(x + 1);
void dormant<type T>() { #error("message"); #error_if(false); }
"""
    path.write_text(source, encoding="utf-8")
    uri = path.as_uri()
    program = {"name": "target enums", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN, unused=True) as client:
        client.open(path, source)
        diagnostics = client.diagnostics(path)
        hidden = {"Windows", "Linux", "Ucrt", "Glibc", "X86_64", "Aarch64", "Os", "Arch", "CLibrary", "target"}
        check(not any(d["severity"] == 1 or (d["code"].startswith("unused.")
                  and any(f"`{name}`" in d["message"] for name in hidden)) for d in diagnostics), repr(diagnostics))
        marked = token_map(client, uri, source)

        def offset(snippet: str, word: str) -> int:
            return source.index(snippet) + snippet.rindex(word)

        def token(at: int) -> Token | None:
            position = point(source, at)
            return marked.get((position["line"], position["character"]))

        for snippet, word, kind in (
            ("#target:Os current", "#target", "macro"),
            ("#target:Os current", "Os", "enum"),
            ("#target:Arch arch", "Arch", "enum"),
            ("#target:CLibrary library", "CLibrary", "enum"),
            ("#target:os == Windows", "os", "aooConstant"),
            ("arch = #target:arch", "arch", "aooConstant"),
            ("#target:c_library == Ucrt", "c_library", "aooConstant"),
            ("#build:flag", "flag", "function"),
            ("#build:option", "option", "function"),
            ("#arith:wrapping", "wrapping", "function"),
            ('#error("message")', "#error", "macro"),
            ("#error_if(false)", "#error_if", "macro"),
        ):
            coordinate = offset(snippet, word)
            check(token(coordinate) == Token(word, kind, False), (snippet, token(coordinate)))
        for suffix, regular in ((":enum:tag_of", "a"), (":enum:variants:len", "Ordinary")):
            builtin = "#target:c_library" if regular == "a" else "#target:Os"
            for index in range(len(suffix)):
                expected = token(source.index(regular + suffix) + len(regular) + index)
                actual = token(source.index(builtin + suffix) + len(builtin) + index)
                check(actual == expected, (builtin + suffix, index, actual, expected))

        for snippet, name, enum in (
            ("#target:Os:Windows", "Windows", "Os"),
            ("if #target:os == Windows", "Windows", "Os"),
            ("testOs() => #target:os == Windows", "Windows", "Os"),
            ("{ Windows =>", "Windows", "Os"),
            ("Linux =>", "Linux", "Os"),
            ("#target:c_library == Ucrt", "Ucrt", "CLibrary"),
        ):
            start = offset(snippet, name)
            hover(client, uri, source, start, name, f"(variant) #target:{enum}:{name}")
            check(token(start) == Token(name, "enumMember", False), (snippet, token(start)))
            check(not definition(client, uri, source, start), snippet)

        document = {"textDocument": {"uri": uri}}
        selected = {**document, "position": point(source, offset("#target:Os:Windows", "Windows"))}
        check(not client.request("textDocument/references", **selected, context={"includeDeclaration": True}), selected)
        check(not client.request("textDocument/typeDefinition", **selected), selected)
        refused(client, "textDocument/prepareRename", "no renameable identifier", **selected)
        refused(client, "textDocument/rename", "no renameable identifier", **selected, newName="Win")
        highlights = client.request("textDocument/documentHighlight", **selected)
        check(span(source, offset("{ Windows =>", "Windows"), "Windows") in [item["range"] for item in highlights], repr(highlights))
        check(not client.request("workspace/symbol", query="Ucrt"), "The compiler's variant must not appear in workspace symbols")

        def symbol_names(symbols: list[Message]) -> set[str]:
            return {symbol["name"] for symbol in symbols} | set().union(*(symbol_names(symbol.get("children", [])) for symbol in symbols))

        symbols = client.request("textDocument/documentSymbol", **document)
        check("current" in symbol_names(symbols) and not hidden.intersection(symbol_names(symbols)), repr(symbols))
        for snippet, word in (("#target:Os current", "#target"), ("#target:Os current", ":"),
                              ("#target:Os current", "Os"), ("#target:Os:Windows", "Windows")):
            start = offset(snippet, word)
            layout = client.request("aoo/memoryLayout", **document, position=point(source, start))
            check(layout["status"] == "missing", repr(layout))


def construction_handles(compiler: Path, root: Path) -> None:
    path = root / "designators.aoo"
    uri = path.as_uri()
    source = ("type Point { public u32 x; }\n"
              "Point make() => Point {.(Point:x) = 1};\n"
              "u32 read(Point p) => p.x;\n"
              "type Zip<type... A, type... B> {}\n"
              "usize ownerIndex = Zip<B := u16>:type:args[0]:parameter_index;\n")
    with server(compiler, root) as client:
        client.open(path, source)
        for version, code in ((1, source), (2, source.replace("Point:x", "Point:missing")),
                              (3, source.replace("= 1", "= 7"))):
            if version != 1:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            if version == 2:
                check(len(issues) == 1 and issues[0]["severity"] == 1 and issues[0]["code"] == "resolve.type-member", repr(issues))
                continue
            check(not issues, repr(issues))
            marked = token_map(client, uri, code)
            check_use(client, path, code, marked, "Point:x", "x", "u32 x", "property", "(field) u32 Point:x")
            use = code.index("Point:x") + len("Point:")
            locations = client.request("textDocument/references", textDocument={"uri": uri}, position=point(code, use),
                                       context={"includeDeclaration": True})
            for offset in (use, code.index("u32 x") + 4, code.index("p.x") + 2):
                check({"uri": uri, "range": span(code, offset, "x")} in locations, repr(locations))
            item = "parameter_index"
            offset = code.index(item)
            hover(client, uri, code, offset, item, "usize Zip<B := u16>:type:args[0]:parameter_index\nZip<B := u16>:type:args[0]:parameter_index = 1")
            check(definition(client, uri, code, offset) is None, "Unexpected declaration for a reflection item")


def reflection(compiler: Path, root: Path) -> None:
    construction_handles(compiler, root)
    path = root / "reflection.aoo"
    uri = path.as_uri()
    source = ("type P { /* Member documentation. */ public u64 id; }\n"
              "type Two { public u64 id; public u32 count; }\n"
              "type Tup<type... Ts> [ public Ts... items; ]\n"
              "trait Draw {}\n"
              "type Args<type T, usize N, trait Tr> {}\n"
              "type Callback = [u64!]u8*(~u32, u8!);\n"
              "enum E as u16 { A, B(u32) }\n"
              "usize n = P:type:size;\n"
              "u16 tag(E e) => E:enum:tag_of(e);\n"
              "auto argumentIndex = Args<u8, 16, Draw>:type:args[0]:index;\n"
              "auto argumentValue = Args<u8, 16, Draw>:type:args[1]:value;\n"
              "trait Constraint = Args<u8, 16, Draw>:type:args[2]:Trait;\n"
              "type Capture = Callback:type:captures[0]:Type;\n"
              "type Parameter = Callback:type:params[0]:Type;\n"
              "type Field = Tup<u16, u32>:type:fields[1]:Type;\n"
              "auto idName = P:id:name;\n"
              "auto traitName = Draw*:type:ElementTrait:trait:name;\n"
              "void generic<type T>(T obj) { for auto f in T:type:fields { auto a = obj.(f); } }\n"
              "void selected(P record, E e) {\n"
              "  u64 a = record.(P:id);\n"
              "  auto value = (E:enum:variants[1])(2u32);\n"
              "  for auto v in E:enum:variants { if v:PayloadType == u32 { auto b = (v)(2u32); } }\n"
              "}\n")
    calls = ("void use(P record, Two t) { generic(record); generic(t); }\n",
             "void use(P record, Two t) { generic(t); generic(record); }\n",
             "")
    with server(compiler, root) as client:
        for version, call in enumerate(calls, 1):
            code = source + call
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(all(issue["severity"] == 2 and issue["code"] == "flow.unreachable" for issue in issues), repr(issues))
            for word, declaration, meaning in (
                ("size", "usize P:type:size\nP:type:size = 8", "size in bytes"),
                ("tag_of", "u16 E:enum:tag_of(E value)", "discriminant value"),
                ("fields", "Tup<u16, u32>:type:fields = (pack Tup<u16, u32>[0], Tup<u16, u32>[1])", "declaration order"),
                ("ElementTrait", "trait Draw*:type:ElementTrait\nDraw*:type:ElementTrait = Draw", "trait that the pointer points to"),
                ("PayloadType", "type v:PayloadType", "payload type"),
            ):
                start = code.index(":" + word) + 1
                for offset in (start, start + len(word) - 1):
                    answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, offset))
                    check(answer and answer["range"] == span(code, start, word), f"{word}: {answer}")
                    value = hover_text(answer)
                    check(value.startswith(declaration) and meaning in value, repr(answer))
                    check(definition(client, uri, code, offset) is None, f"unexpected declaration of {word}")
            for snippet, index, expected in (
                (":args[0]", "[0]", "type T\nT = u8"),
                (":args[1]", "[1]", "(comptime) usize N\nN = 16"),
                (":args[2]", "[2]", "trait Tr\nTr = Draw"),
                (":captures[0]", "[0]", "(capture) u64!"),
                (":params[0]", "[0]", "(parameter) ~u32"),
                (":fields[1]", "[1]", "(field) u32 Tup<u16, u32>[1]"),
                (":variants[1]", "[1]", "(variant) E:B(u32)"),
            ):
                start = code.index(snippet) + snippet.rindex(index)
                answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, start))
                check(answer and answer["range"] == span(code, start, index) and hover_text(answer) == expected, repr(answer))
                actual = definition(client, uri, code, start)
                expected_site = {"uri": uri, "range": span(code, code.index("B(u32)"), "B")} if "variant" in snippet else None
                check(actual == expected_site, repr(actual))
            marked = token_map(client, uri, code)
            for use in ("P:id:name", "record.(P:id"):
                check_use(client, path, code, marked, use, "id", "u64 id", "property", "(field) u64 P:id")
            use = code.index("obj.(f)") + len("obj.(")
            binding = code.index("auto f in") + len("auto ")
            hover(client, uri, code, use, "f", "auto f in T:type:fields")
            check(definition(client, uri, code, use) == {"uri": uri, "range": span(code, binding, "f")}, "loop binding")
            references = client.request("textDocument/references", textDocument={"uri": uri}, position=point(code, use),
                                        context={"includeDeclaration": True})
            check(references and all({"uri": uri, "range": span(code, at, "f")} in references for at in (binding, use)),
                  repr(references))
            highlights = client.request("textDocument/documentHighlight", textDocument={"uri": uri}, position=point(code, use))
            check(highlights and all({"range": span(code, at, "f"), "kind": 1} in highlights for at in (binding, use)), repr(highlights))
            use = code.index("(v)(2u32)") + 1
            binding = code.index("auto v in") + len("auto ")
            hover(client, uri, code, use, "v", "(variant) E:B(u32)")
            check(definition(client, uri, code, use) == {"uri": uri, "range": span(code, binding, "v")}, "variant loop binding")

        incomplete = source + "usize partial = P:type:fields["
        client.edit(path, 4, incomplete)
        check(client.diagnostics(path, 4), "missing malformed-path diagnostics")
        start = incomplete.rindex(":fields") + 1
        hover(client, uri, incomplete, start, "fields", "P:type:fields")
        check(definition(client, uri, incomplete, start) is None, "definition for an incomplete reflection path")
        changed = source.replace("u64 id;", "u32 id;", 1).replace("u64 a =", "u32 a =")
        client.edit(path, 5, changed)
        client.diagnostics(path, 5)
        start = changed.index("P:id:name") + len("P:")
        hover(client, uri, changed, start, "id", "(field) u32 P:id")

    reflection_edits(compiler, root)
    reflection_value_path_edits(compiler, root)
    reflected_field_default_edits(compiler, root)



def reflected_field_default_edits(compiler: Path, root: Path) -> None:
    path = root / "reflected-field-defaults.aoo"
    uri = path.as_uri()
    source = (
        "type Settings { public u16 port = 8080; }\n"
        "bool optional = Settings:port:has_default;\n"
        "u16 port() => Settings:port:default_value;\n"
        "#error_if(!Settings:port:has_default);\n"
        "#error_if(Settings:port:default_value != 8080);\n"
    )
    missing = source.split("#error_if", 1)[0].replace(" = 8080", "") + "#error_if(Settings:port:has_default);\n"
    updated = source.replace("u16", "u32").replace("8080", "4040")
    with server(compiler, root) as client:
        client.open(path, source)
        for version, code, field_type in ((1, source, "u16"), (2, missing, "u16"), (3, updated, "u32")):
            if version > 1:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            if version == 2:
                check(len(issues) == 1 and issues[0]["severity"] == 1 and
                      issues[0]["code"] == "type.field-default" and
                      issues[0]["range"] == span(code, code.index("default_value"), "default_value"), repr(issues))
            else:
                check(not issues, repr(issues))
            marked = token_map(client, uri, code)
            site = code.index(f"{field_type} port") + len(field_type) + 1
            uses: list[int] = []
            for item, result, meaning in (
                ("has_default", "bool", "Whether a value construction may omit this field."),
                ("default_value", field_type, "Creates a new value from the field's declared default."),
            ):
                use = f"Settings:port:{item}"
                field = code.index(use) + len("Settings:")
                uses.append(field)
                check_use(client, path, code, marked, use, "port", f"{field_type} port",
                          "property", f"(field) {field_type} Settings:port")
                start = field + len("port:")
                if item == "default_value" and version == 2:
                    continue
                hover(client, uri, code, start, item, f"{result} Settings:port:{item}")
                hover(client, uri, code, start, item, meaning)
                check(definition(client, uri, code, start) is None, f"unexpected declaration for {item}")
            position = point(code, uses[0])
            references = client.request("textDocument/references", textDocument={"uri": uri}, position=position,
                                        context={"includeDeclaration": True})
            highlights = client.request("textDocument/documentHighlight", textDocument={"uri": uri}, position=position)
            for at in (site, *uses):
                location = span(code, at, "port")
                check({"uri": uri, "range": location} in references, repr(references))
                check({"range": location, "kind": 1} in highlights, repr(highlights))


def reflection_value_path_edits(compiler: Path, root: Path) -> None:
    path = root / "reflection-value-path.aoo"
    uri = path.as_uri()
    source = ("type P { public u8 x; }\n"
              "type R { public P p; }\n"
              "P make(u8 n) => {x = n};\n"
              "type Call = ((make(2))):x:Type;\n"
              "void read(R r) { type Field = r.p:x:Type; }\n")
    warning = {"type.unevaluated-path": span(source, source.index("make(2)"), "make(2)")}
    with server(compiler, root) as client:
        client.open(path, source)
        for version, text in enumerate((source, source.replace("r.p:x:Type", "r.p:x:"), source), 1):
            if version > 1:
                client.edit(path, version, text)
            issues = client.diagnostics(path, version)
            if version == 2:
                check(any(issue["code"] == "parse.expected-token" for issue in issues), repr(issues))
            else:
                check(len(issues) == 1 and issues[0]["severity"] == 2 and
                      {issue["code"]: issue["range"] for issue in issues} == warning, repr(issues))
            for use, word, site in (("make(2)", "make", "make(u8 n)"), ("r.p", "p", "p;")):
                at = text.index(use) + use.index(word)
                expected = {"uri": uri, "range": span(text, text.index(site), word)}
                check(definition(client, uri, text, at) == expected, f"missing definition for {use}")
            at = text.index(":x:Type") + 1
            check(definition(client, uri, text, at) == {"uri": uri, "range": span(text, text.index("x;"), "x")}, "call path field")
            hover(client, uri, text, at + len("x:"), "Type", "type ((make(2))):x:Type")

        scoped = ("enum E { A, B }\nvoid f<type T>() {\n    usize n = 1;\n"
                  "    { usize i = n + 1; auto tag = E:enum:variants[i]:tag; }\n}\n")
        client.edit(path, 4, scoped)
        issues = client.diagnostics(path, 4)
        expected = {"type.pack-index": span(scoped, scoped.index("[i]") + 1, "i")}
        check(len(issues) == 1 and {issue["code"]: issue["range"] for issue in issues} == expected, repr(issues))


def reflection_edits(compiler: Path, root: Path) -> None:
    path = root / "reflection-edits.aoo"
    uri = path.as_uri()
    source = ("type P {\n"
              "    /// The first field.\n"
              "    public u8 first;\n"
              "}\n"
              "type Q { public u32 second; }\n"
              "void see<type T>(T obj) {\n"
              "    for auto f in T:type:fields {\n"
              "        auto name = f:name;\n"
              "        auto value = obj.(f);\n"
              "    }\n"
              "    auto firstName = T:type:fields[0]:name;\n"
              "}\n"
              "void extra<type T, enum E>() {\n"
              "    type Argument = T:type:args[0]:Type;\n"
              "    type Parameter = T:type:params[0]:Type;\n"
              "    type Capture = T:type:captures[0]:Type;\n"
              "    auto label = E:enum:variants[0]:name;\n"
              "}\n")
    uses = ("", "see(p);", "see(p); see(q);", "see(q); see(p);", "")
    with server(compiler, root) as client:
        for version, use in enumerate(uses, 1):
            code = source + f"void use(P p, Q q) {{ {use} }}\n"
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            check(not client.diagnostics(path, version), f"unexpected diagnostics in reflection edit {version}")
            specific = version == 2
            binding = code.index("auto f in") + len("auto ")
            for snippet in ("f:name", "obj.(f)"):
                at = code.index(snippet) + snippet.index("f")
                hover(client, uri, code, at, "f", "(field) u8 P:first" if specific else "auto f in T:type:fields")
                check(definition(client, uri, code, at) == {"uri": uri, "range": span(code, binding, "f")}, snippet)
            index = code.index("fields[0]") + len("fields")
            hover(client, uri, code, index, "[0]", "(field) u8 P:first" if specific else "auto T:type:fields[0]")
            expected: Message | None = {"uri": uri, "range": span(code, code.index("first;"), "first")} if specific else None
            check(definition(client, uri, code, index) == expected, f"index definition in reflection edit {version}")
            if specific:
                hover(client, uri, code, index, "[0]", "The first field.")
            for snippet in ("f:name", "T:type:fields[0]:name"):
                at = code.index(snippet) + snippet.index("name")
                hover(client, uri, code, at, "name", f"u8[] {snippet}")
                hover(client, uri, code, at, "name", "The name of the field.")
                check(definition(client, uri, code, at) is None, snippet)
            for pack, kind, item in (("args", "argument", "Type"), ("params", "parameter", "Type"),
                                     ("captures", "capture", "Type"), ("variants", "variant", "name")):
                prefix = f"E:enum:{pack}" if kind == "variant" else f"T:type:{pack}"
                at = code.index(prefix + "[0]") + len(prefix)
                hover(client, uri, code, at, "[0]", f"auto {prefix}[0]")
                check(definition(client, uri, code, at) is None, prefix)
                item_at = at + len("[0]:")
                ty = "u8[]" if item == "name" else "type"
                hover(client, uri, code, item_at, item, f"{ty} {prefix}[0]:{item}")
                check(definition(client, uri, code, item_at) is None, item)

        malformed = source.replace("T:type:fields[0]:name", "T:type:fields[")
        client.edit(path, 6, malformed)
        check(client.diagnostics(path, 6), "missing diagnostics after malformed reflection edit")
        start = malformed.rindex(":fields") + 1
        hover(client, uri, malformed, start, "fields", "auto... T:type:fields")
        check(definition(client, uri, malformed, start) is None, "invented definition after malformed reflection edit")
        client.edit(path, 7, source)
        check(not client.diagnostics(path, 7), "diagnostics persisted after restoring reflection path")
        index = source.index("fields[0]") + len("fields")
        hover(client, uri, source, index, "[0]", "auto T:type:fields[0]")
        hover(client, uri, source, index + len("[0]:"), "name", "u8[] T:type:fields[0]:name")

        broken = ("enum E { A, B }\n"
                  "void f<type T>() { auto n = E:enum:variants[1 + 2]:tag; }\n"
                  "usize size = E:enum:variants:len<u8>;\n")
        client.edit(path, 8, broken)
        diagnostics = client.diagnostics(path, 8)
        actual = {issue["code"]: issue["range"] for issue in diagnostics}
        check(len(diagnostics) == 2 and actual == {"type.pack-index": span(broken, broken.index("1 + 2"), "1 + 2"),
              "type.argument-count": span(broken, broken.index("len"), "len")}, repr(diagnostics))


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
    program: Message = {
        "name": "Incomplete SharedPtr type",
        "arguments": memory_without_shared_ptr(ROOT, callable_types),
    }
    with server(compiler, ROOT, [program]) as client:
        text = callable_types.read_text("utf-8-sig")
        client.open(callable_types, text)
        start = text.index("get()??->value + b + c")
        for offset in (start, start + len("get")):
            answer = client.request("textDocument/hover", textDocument={"uri": callable_types.as_uri()}, position=point(text, offset))
            check(answer is None, repr(answer))