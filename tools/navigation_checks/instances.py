from __future__ import annotations

from pathlib import Path

from test_frontend import ROOT, check
from lsp_checks.client import Client, Message, server

from .inlays import hints
from .support import (
    Token,
    point,
    span,
    token_map,
    definition,
    hover,
    check_use,
    MARKDOWN,
    exact,
    hover_sections_text,
)


def generic_reexport_hover(compiler: Path, root: Path) -> None:
    library, relay, app = (root / name for name in ("hover_base.aoo", "hover_relay.aoo", "hover_app.aoo"))
    files = {
        library: "module base:types;\npublic:\ntype Item<type T> {}\nexport module:Item as Published;\nexport module:Published as Another;\nprivate:\nvoid local(module:Item<i32> item) {}",
        relay: "module relay; export base:types:Published as Item;",
        app: "import relay:Item; import relay:Item as Local; void use(Item<u8> first, Local<i32> second) {}",
    }
    for path, contents in files.items():
        path.write_bytes(contents.encode())
    program: Message = {"name": "hover-reexport", "arguments": ["--no-std", *(path.name for path in files)]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        for path, contents in files.items():
            client.open(path, contents)
        check(not client.diagnostics(app), "valid re-export has diagnostics")
        exported = f"Exported as `Published` in {library}:4.\n\nExported as `Another` in {library}:5."
        exact(client, library, files[library], "type Item", "Item", "public type Item<type T>", exported)
        exact(client, relay, files[relay], "types:Published", "Published", "public type Item<type T>", exported)
        exact(client, app, files[app], "Item<u8>", "Item", "import type base:types:Item<type T>", exported, layout=(0, 1))
        exact(client, app, files[app], "Local<i32>", "Local", "(alias = base:types:Item) type Local<type T>", exported, layout=(0, 1))
        check(definition(client, app.as_uri(), files[app], files[app].index("Local<i32>")) ==
              {"uri": library.as_uri(), "range": span(files[library], files[library].index("Item"), "Item")},
              "aliased re-export lost the original definition")
        original = {"uri": library.as_uri(), "range": span(files[library], files[library].index("Item"), "Item")}
        source = files[library]
        exact(client, library, source, "void local", "local", "private void local(module:Item<i32> item)")
        own = source.index("export module:")
        semantic = token_map(client, library.as_uri(), source)
        for offset in (source.index("module:", own), source.rindex("module:")):
            pos = point(source, offset)
            check(semantic[pos["line"], pos["character"]] == Token("module", "keyword", False), repr(semantic))
        item = source.index("Item", own)
        published = source.index("Published", own)
        for word, site in (("Item", item), ("Published", published)):
            hover(client, library.as_uri(), source, site, word, "Exported as `Published`")
            check(definition(client, library.as_uri(), source, site) == original, f"{word} lost its original declaration")
            refs = client.request("textDocument/references", textDocument={"uri": library.as_uri()},
                                  position=point(source, site), context={"includeDeclaration": True})
            expected = [
                original,
                {"uri": library.as_uri(), "range": span(source, item, "Item")},
                {"uri": library.as_uri(), "range": span(source, published, "Published")},
                {"uri": app.as_uri(), "range": span(files[app], files[app].index("Item<u8>"), "Item")},
                {"uri": app.as_uri(), "range": span(files[app], files[app].index("Local<i32>"), "Local")},
            ]
            check(all(location in refs for location in expected), repr(refs))


def sticky_hover_bindings(compiler: Path, root: Path) -> None:
    container, memory, client_file = (ROOT / "std/container/array.aoo", ROOT / "std/memory.aoo", root / "bindings.aoo")
    imported = ("import std:container:Array as Arr;\r\n"
                "import std:container:Array as Buffer;\r\n"
                "import module std:io as io2;\r\n"
                "type Array {}\r\n"
                "void use(Arr<u8> entries, Buffer<u8> spare, Array same) { io2:println(\"ok\"); }")
    container_text = container.read_bytes().decode()
    memory_text = memory.read_bytes().decode()
    array_docs = (
        "An owned sequence of elements. Growth invalidates pointers and slices into it.\n\n"
        "Removing elements destroys or transfers them. Insertion and removal may move later elements without growing the array.\n"
        "\n"
        "```aoo\n"
        "import std:container:Array;\n"
        "Array<i32>! scores = Array<i32>:new();\n"
        "scores.push(5);\n"
        "scores.insert(0, 3);\n"
        "if (scores.len() != 2 || scores[0] != 3 || scores.pop() != 5) return 1;\n"
        "```"
    )
    clone_docs = (
        "A value that can make an independent copy of itself.\n"
        "\n"
        "```aoo\n"
        "import std:{Clone, text:String};\n"
        "String! original = String:new(\"oak\");\n"
        "String copy = Clone:clone(original);\n"
        "original[0]! = 'O';\n"
        "if (copy != \"oak\") return 1;\n"
        "```"
    )
    alloc_docs = (
        "Allocates `size` uninitialized bytes using the C allocator.\n\n"
        "Returns null if allocation fails. A zero-byte request follows the C allocator's behavior.\n\n"
        "Release the allocation with std:memory:free after destroying any values stored there.\n"
        "\n"
        "```aoo\n"
        "import std:memory:{allocRaw, free};\n"
        "u8!* byte = allocRaw(1) as u8!*? else return 1;\n"
        "*byte := 7;\n"
        "u8 value = *byte;\n"
        "free(byte);\n"
        "if (value != 7) return 2;\n"
        "```"
    )
    io_docs = "Buffered byte input and output, standard streams, and byte sources and destinations."
    with server(compiler, root) as client:
        for path, text in ((container, container_text), (memory, memory_text), (client_file, imported)):
            client.open(path, text)
        for snippet in ("type Array<", "Array<T> new"):
            exact(client, container, container_text, snippet, "Array", "export type Array<type T>", array_docs, plaintext=True)
        for snippet in ("std:{Clone", "trait Clone if canCopy<T>"):
            exact(client, container, container_text, snippet, "Clone", "import trait std:Clone", clone_docs, plaintext=True)
        exact(client, container, container_text, "memory:{allocRaw", "allocRaw",
              "import void*? std:memory:allocRaw(usize size)", alloc_docs, plaintext=True)
        exact(client, client_file, imported, ":Array as Arr", "Array",
              "import type std:container:Array<type T>", array_docs, plaintext=True)
        for name, snippets in (("Arr", ("as Arr", "Arr<u8>")), ("Buffer", ("as Buffer", "Buffer<u8>"))):
            for snippet in snippets:
                expected = f"(alias = std:container:Array) type {name}<type T>"
                exact(client, client_file, imported, snippet, name, expected, array_docs, plaintext=True,
                      layout=(24, 8) if "<u8>" in snippet else None)
        exact(client, client_file, imported, "Array same", "Array", "type Array", plaintext=True, layout=(0, 1))
        for snippet in ("as io2", "io2:println"):
            exact(client, client_file, imported, snippet, "io2", "(alias = std:io) module io2", io_docs, plaintext=True)
        exact(client, memory, memory_text, "free as", "free", "import void free(~void*? _Block)", plaintext=True, prototype="(C) void free(void *_Block)")
        for snippet in ("as release", "release(p as"):
            exact(client, memory, memory_text, snippet, "release",
                  "(alias = free) void release(~void*? _Block)", plaintext=True, prototype="(C) void free(void *_Block)")
        exact(client, memory, memory_text, "free<", "free", "export void free<type T>(T!* p)",
              "Releases a live heap allocation at its original address.\n\n"
              "Destroy any values in the allocation first. All pointers and slices into the allocation become invalid.\n\n"
              "See the example for std:memory:alloc.", plaintext=True)


def comptime_value_hovers(compiler: Path, root: Path) -> None:
    path = root / "comptime_value_hovers.aoo"
    definitions = r'''void collect<u8[auto]... Pieces, type... Ts>(Ts... values) {}
void show<u8[2] Bytes := "hi">() {}
void use(u32 n) {
    collect(f"Hello, World!\n");
    collect(f"Hello, World!\x0a");
    collect(fr#"C:\{{a}}{n}"#);
    collect(f"茅 {{literal}} {n}\u{1F680}");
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
                ('collect(f"茅', "collect", r'Pieces = (pack "茅 {literal} ", "\u{1F680}")'),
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


HOVER_LIMITS = {"groups": 5, "lines": 12, "characters": 1000, "condition": 80, "pack": 8}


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
            assert location is not None  # The definition checks above require a declaration.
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
            views: list[str] = []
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


def condition_keywords(compiler: Path, root: Path) -> None:
    path = root / "condition_keywords.aoo"
    base = """type Gate { bool op if(self) => true; }
void exercise<type T, usize N>(T value) {
    if (value) {}
    i32 choice = if (value) 1 else 0;
    for value { break; }
    for (i32! i = 0; value; i++) { break; }
}
void custom<type T, usize N>(T gate) {
    if (gate) {}
    i32 choice = if (gate) 1 else 0;
    for gate { break; }
    for (i32! i = 0; gate; i++) { break; }
}
void declaration<usize N>() if N > 0 {}
void plain<type T>(T x) { if x {} }
void same<type T, usize N>(T other) { if other {} }
"""
    first = """void first(bool b, Gate g) {
    exercise<bool, 1>(b);
    custom<Gate, 1>(g);
    declaration<1>();
    plain<bool>(b);
    same<bool, 1>(b);
}
"""
    second = """void second(bool b, Gate g) {
    exercise<bool, 2>(b);
    custom<Gate, 2>(g);
    declaration<2>();
    same<bool, 2>(b);
}
"""
    uri = path.as_uri()
    gate = {"uri": uri, "range": span(base, base.index("op if"), "op")}
    builtin_sites = (("if (value) {}", "if"), ("choice = if (value)", "if"), ("for value", "for"),
                     ("for (i32! i = 0; value", "for"))
    custom_sites = tuple((snippet.replace("value", "gate"), word) for snippet, word in builtin_sites)
    sites = (*builtin_sites, *custom_sites, ("if N > 0", "if"), ("if x", "if"), ("if other", "if"))

    def views(client: Client, code: str, has_instances: bool) -> list[tuple[str | None, Message | list[Message] | None]]:
        tokens = token_map(client, uri, code)
        found = []
        for snippet, word in sites:
            at = code.index(snippet) + snippet.index(word)
            position = point(code, at)
            token = tokens.get((position["line"], position["character"]))
            check(token is None, (snippet, token))
            answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=position)
            target = definition(client, uri, code, at)
            if has_instances and (snippet, word) in custom_sites:
                check(target == gate, (snippet, target))
            found.append((hover_sections_text(answer) if answer else None, target))
        return found

    versions = ("", first, first + second, "", first + second)
    with server(compiler, root, capabilities=MARKDOWN) as client:
        seen = []
        for version, calls in enumerate(versions, 1):
            code = base + calls
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            seen.append(views(client, code, bool(calls)))
        check(seen[0] == seen[3] and seen[2] == seen[4], repr(seen))
        check(seen[2][-2][0] == "bool bool:op if(self) if (T = bool)\n\nBuilt-in operator.", repr(seen[2][-2]))
        check(seen[2][-1][0] == ("bool bool:op if(self) if (T = bool, N = 1)\n"
                                  "bool bool:op if(self) if (T = bool, N = 2)\n\nBuilt-in operator."), repr(seen[2][-1]))

    with server(compiler, root, capabilities=MARKDOWN) as client:
        code = base + first + second
        client.open(path, code)
        check(not client.diagnostics(path), "reopened conditional file")
        check(views(client, code, True) == seen[2], "reopened conditional keywords differ from the edited file")


def fixed_receiver_operators(compiler: Path, root: Path) -> None:
    path = root / "fixed_receiver_operators.aoo"
    code = """trait Check { void inspect<usize N>(self); }
type Num {
    dup = auto;
    bool op if(self) => true;
    Num op+(self, Num other) => {};
}
trait Check in bool {
    void inspect<usize N>(self) {
        bool copy = self;
        if (self) {}
        if (copy) {}
        for (i32! i = 0; self; i++) { break; }
        for (i32! i = 0; copy; i++) { break; }
        bool negSelf = !self;
        bool negCopy = !copy;
        bool eqSelf = self == true;
        bool eqCopy = copy == true;
    }
}
trait Check in i32 {
    void inspect<usize N>(self) {
        i32 copy = self;
        i32 addSelf = self + 1;
        i32 addCopy = copy + 1;
        i32 negSelf = -self;
        i32 negCopy = -copy;
        bool lessSelf = self < 3;
        bool lessCopy = copy < 3;
        i64 castSelf = self as i64;
        i64 castCopy = copy as i64;
    }
}
trait Check in u8[] {
    void inspect<usize N>(self) {
        u8[] copy = self;
        u8 atSelf = self[0];
        u8 atCopy = copy[0];
        for auto a in self { u8 total = a + 1u8; }
        for auto b in copy {}
    }
}
trait Check in Num {
    void inspect<usize N>(self) {
        Num copy = self;
        if (self) {}
        if (copy) {}
        Num sumSelf = self + self;
        Num sumCopy = copy + copy;
    }
}
type Flag = bool;
trait Edit { void test<usize N>(self!); }
trait Edit in Flag {
    void test<usize N>(self!) {
        Flag copy = self;
        if (self) {}
        if (copy) {}
    }
}
trait Take { void consume<usize N>(~self); }
trait Take in i32 {
    void consume<usize N>(~self) {
        i32 copy = self;
        i32 owned = -self;
        i32 other = -copy;
    }
}
void call(bool! b, i32 i, u8[] s, Num n) {
    Check:inspect<1>(b); Check:inspect<2>(b);
    Check:inspect<1>(i); Check:inspect<2>(i);
    Check:inspect<1>(s); Check:inspect<2>(s);
    Check:inspect<1>(n); Check:inspect<2>(n);
    Edit:test<1>(b!); Edit:test<2>(b!);
    Take:consume<1>(i); Take:consume<2>(i);
}
"""
    builtin = "Built-in operator."
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        for square, snippet, word, signature, docs in (
            ("bool", "if ({})", "if", "bool bool:op if(self)", builtin),
            ("bool", "for (i32! i = 0; {}", "for", "bool bool:op if(self)", builtin),
            ("bool", "!{};", "!", "bool bool:op!(self)", builtin),
            ("bool", "{} == true", "==", "bool bool:op==(self, bool other)", builtin),
            ("i32", "{} + 1", "+", "i32 i32:op+(self, i32 other)", builtin),
            ("i32", "-{};", "-", "i32 i32:op-(self)", builtin),
            ("i32", "{} < 3", "<", "bool i32:op<(self, i32 other)", builtin),
            ("u8[]", "{}[0]", "[", "u8* u8[]:op[](self, usize index)", builtin),
            ("u8[]", "in {}", "in", "u8*~>void u8[]:op in(~self)", builtin),
            ("Num", "if ({})", "if", "bool Num:op if(self)", ""),
            ("Num", "{} + {}", "+", "Num Num:op+(self, Num other)", ""),
            ("Flag", "if ({})", "if", "bool bool:op if(self)", builtin),
            ("Take", "-{};", "-", "i32 i32:op-(self)", builtin),
        ):
            group = f"trait Check in {square} {{" if square not in ("Flag", "Take") else (
                "trait Edit in Flag" if square == "Flag" else "trait Take in i32")
            start = code.index(group)
            body = code[start:code.index("\n}", start)]
            for name in ("self", "copy"):
                target = snippet.replace("{}", name)
                exact(client, path, code, body, word, signature, docs, within=body.index(target) + target.index(word))
        for name in ("self", "copy"):
            exact(client, path, code, f"{name} as i64", "as", "i32:op i64(~self)", builtin, expression="i32 as i64")


def dependent_receiver_operators(compiler: Path, root: Path) -> None:
    path = root / "dependent_receiver_operators.aoo"
    code = """type Gate { bool op if(self) => true; }
type Box<type T> {
    public T value;
    public void inspect(self) { if (self.value) {} }
}
trait Advance { void advance<usize N>(self); }
trait Advance in type T* {
    void advance<usize N>(self) { auto next = self + 1; }
}
trait Test {
    i32 op+(self, i32 offset);
    void test<usize N>(self) { i32 total = self + 2; }
}
type First { trait Test { i32 op+(self, i32 offset) => offset; } }
type Second { trait Test { i32 op+(self, i32 offset) => 2 * offset; } }
void call(Box<bool> box, Box<Gate> other, i32* a, u8* b, First x, Second y) {
    box.inspect(); other.inspect();
    Advance:advance<1>(a); Advance:advance<2>(b);
    Test:test<1>(x); Test:test<2>(y);
}
"""
    uri = path.as_uri()
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        for snippet, word in (("if (self.value)", "if"), ("self + 1", "+")):
            at = code.index(snippet) + snippet.index(word)
            answer = client.request("textDocument/hover", textDocument={"uri": uri}, position=point(code, at))
            check(answer and hover_sections_text(answer).count("if (") == 2, (snippet, answer))
        exact(client, path, code, "self + 2", "+",
              "i32 First:op+(self, i32 offset) if (N = 1)\ni32 Second:op+(self, i32 offset) if (N = 2)")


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
            results: list[str] = []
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
    branch = 'void probe<u8[auto] Key>() { auto chosen = if (Key[48] == 65) 0u8 else 0u16; }\n'
    pair = [f'void call{i}() {{ probe<"{"茅" * 16}{value}{"位" * 16}">(); }}\n' for i, value in enumerate(("A", "B"))]
    with server(compiler, root, stdio=True) as client:
        client.open(path, branch)
        client.diagnostics(path)
        check(not hints(client, path, branch), "A speculative branch contributed an implicit conversion")
        code = branch + "".join(pair)
        client.edit(path, 2, code)
        check(not [issue for issue in client.diagnostics(path, 2) if issue["severity"] == 1], code)
        answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, code.index("auto chosen")))
        assert answer
        check(sorted(hover_sections_text(answer).splitlines()) == ["auto = u16", "auto = u8"], repr(answer))

        # The two keys match different branches, but the displayed type is the same.
        code = branch.replace("0u16", "1u8") + "".join(pair)
        client.edit(path, 3, code)
        check(not [issue for issue in client.diagnostics(path, 3) if issue["severity"] == 1], code)
        answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, code.index("auto chosen")))
        assert answer
        check(hover_sections_text(answer) == "auto = u8", repr(answer))

        tail = branch.replace("Key[48]", "Key[64]")
        code = tail + "".join(f'void tail{i}() {{ probe<"{tags}{value}">(); }}\n' for i, value in enumerate(("A", "B")))
        client.edit(path, 4, code)
        check(not [issue for issue in client.diagnostics(path, 4) if issue["severity"] == 1], code)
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
        oversized = tail.replace("u8[auto] Key", "u8[auto] Key, " + params)
        code = oversized + f'void invoke() {{ probe<"{tags}A", ' + ", ".join("0" for _ in names) + ">(); }\n"
        client.edit(path, 5, code)
        check(not [issue for issue in client.diagnostics(path, 5) if issue["severity"] == 1], code)
        answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, code.index("auto chosen")))
        assert answer
        check(hover_sections_text(answer) == "auto = u8", repr(answer))

        equal = "void same<type T, usize N>(T x) { auto sum = x + x; }\nvoid invoke() { same<u8, 1>(1); same<u8, 2>(1); }\n"
        client.edit(path, 6, equal)
        check(not [issue for issue in client.diagnostics(path, 6) if issue["severity"] == 1], equal)
        answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(equal, equal.index("auto sum")))
        assert answer
        check(hover_sections_text(answer).splitlines() == [f"auto = u8 if (T = u8, N = {n})" for n in (1, 2)], repr(answer))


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
            got: list[str] = []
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