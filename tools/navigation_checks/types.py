from __future__ import annotations

from pathlib import Path

from test_frontend import ROOT, check
from lsp_checks.client import server

from .support import point, span, token_map, definition, hover_text, hover, MARKDOWN, exact, shared_ptr_program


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
    auto count = cfg.count;
    auto spare = cfg.spare;
    auto steps = cfg.steps;
    auto text = cfg.text;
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
    auto writable = x!;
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
    sizes = {**{f"{prefix}{width}": width // 8 for prefix in ("u", "i") for width, _ in unsigned},
             "usize": 8, "isize": 8, "f32": 4, "f64": 8, "bool": 1, "void": 0}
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
                exact(client, path, code, f"= {name};", name, name, docs, plaintext=plaintext,
                      layout=(sizes[name], max(1, sizes[name])))
            for snippet, name in (("Cell<u32>", "u32"), ("Cell<void>", "void"), ("u32:type:size", "u32"),
                                  ("u32 ==", "u32"), ("== u32", "u32")):
                exact(client, path, code, snippet, name, name, descriptions[name], plaintext=plaintext,
                      layout=(sizes[name], max(1, sizes[name])))
            for snippet in ("^ halt", "[]^()"):
                exact(client, path, code, snippet, "^", "^",
                      "The ear of a manul that has gone into hiding and will not come back. A function with this return type never returns.",
                      plaintext=plaintext, layout=(0, 1))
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

        def role(snippet: str, word: str, kind: str, signature: str, docs: str = "", *, layout: tuple[int, int] | None = None) -> None:
            pos = point(code, code.index(snippet) + snippet.index(word))
            site = pos["line"], pos["character"]
            check(site in marked and marked[site].kind == kind, f"{snippet}: {marked.get(site)}")
            exact(client, path, code, snippet, word, signature, docs, layout=layout)

        role("dup = void", "void", "aooLiteral", "dup = void", "Disables duplication of this type.")
        role("T == void", "void", "type", "void", "A 0-byte type with no values.", layout=(0, 1))
        for snippet in ("i32*? p = void", "p == void"):
            role(snippet, "void", "aooLiteral", "(literal) i32*? = void",
                 "The null value of a nullable pointer. It points to no object.")
        for snippet in ("f = void", "f == void"):
            role(snippet, "void", "aooLiteral", "(literal) []i32()? = void",
                 "The null value of a nullable closure. No function is bound.")
        role("[a, void]", "void", "aooLiteral", "(skip) void", "Skips this field or element without binding, moving or duplicating it.")
        role("[auto, 2]", "auto", "aooLiteral", "(default) auto = 1", "Uses the default value of field `a`.")
        role("[auto; 2]", "auto", "aooLiteral", "(default) auto\n\na = 1\nb = 2", "Uses the default value of each corresponding field.")
        for snippet, name, value in (("<auto>", "N", "1"), ("(auto)", "value", "N"),
                                     ("N := auto", "N", "1"), ("value := auto", "value", "N")):
            role(snippet, "auto", "aooLiteral", f"(default) auto = {value}", f"Uses the default value of parameter `{name}`.")
        role("xs := auto", "auto", "aooLiteral", "(default) auto = (pack 1, 2)", "Uses all default values of parameter pack `xs`.")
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


def default_placeholders(compiler: Path, root: Path) -> None:
    library = root / "library.aoo"
    library.write_text('''module library;
export void iota(~u32 i := 1, u32 j := 2) {}
export void encode<u8[auto] bytes := "aa">() {}
export void collect(u8... xs := 1; 2; 3; 4; 5; 6; 7; 8; 9; 10) {}
export trait Scale { i32 scaled(self, i32 factor := 7); }
export type Renamed {
    public i32 side;
    public i32 scaled(self, i32 scale := 9) => self.side * scale;
    trait Scale { i32 scaled(self, i32 k) => self.side * k; }
}
''', encoding="utf-8")
    path = root / "default_placeholders.aoo"
    code = '''import module library;
import library:Scale;
void pick<u8 N>(u8 x := N + 1) {}
void tag<u8 K, u8 N := K + 1>() {}
type Duo<u8 N> [ public u8 a = N; public u8 b = N + 1; ]
void repeat<u8 M>() {
    pick<M>(auto);
    tag<K := M, N := auto>();
    Duo<M> both = [auto; 2];
}
void uses() {
    library:iota(j := auto, i := auto);
    library:encode<bytes := auto>();
    library:collect(xs := auto);
    library:Renamed value {side = 3};
    (Scale in value).scaled(factor := auto);
    value.scaled(scale := auto);
    repeat<3>(); repeat<5>();
}
'''
    program = {"name": "default-placeholders", "arguments": [path.name, library.name, "--no-std"]}
    for plaintext in (False, True):
        with server(compiler, root, [program], capabilities={} if plaintext else MARKDOWN, stdio=True) as client:
            client.open(path, code)
            check(not (issues := client.diagnostics(path)), repr(issues))
            for snippet, value, description in (
                ("i := auto", "1", "parameter `i`"), ("j := auto", "2", "parameter `j`"),
                ("bytes := auto", '"aa"', "parameter `bytes`"),
                ("xs := auto", "(pack 1, 2, 3, 4, 5, 6, 7, 8, ...)", "parameter pack `xs`"),
                ("factor := auto", "7", "parameter `factor`"),
                ("scale := auto", "9", "parameter `scale`"),
            ):
                docs = ("Uses all default values of " if "pack" in description else "Uses the default value of ") + description + "."
                exact(client, path, code, snippet, "auto", f"(default) auto = {value}", docs, plaintext=plaintext, caret=3)
            exact(client, path, code, "pick<M>(auto)", "auto",
                  "(default) auto = N + 1\n\nauto = 4 if (M = 3)\nauto = 6 if (M = 5)",
                  "Uses the default value of parameter `x`.", plaintext=plaintext)
            exact(client, path, code, "N := auto", "auto",
                  "(default) auto = K + 1\n\nauto = 4 if (M = 3)\nauto = 6 if (M = 5)",
                  "Uses the default value of parameter `N`.", plaintext=plaintext)
            exact(client, path, code, "[auto; 2]", "auto",
                  "(default) auto\n\na = N\nb = N + 1\n\nif (M = 3)\na = 3\nb = 4\n\nif (M = 5)\na = 5\nb = 6",
                  "Uses the default value of each corresponding field.", plaintext=plaintext)

            unresolved = "void uses() { missing(x := auto); }"
            client.edit(path, 2, unresolved)
            check(client.diagnostics(path, 2), "the missing call was not diagnosed")
            exact(client, path, unresolved, "x := auto", "auto", "(default) auto",
                  "Uses the default value of this parameter. A parameter pack uses all its defaults.", plaintext=plaintext)


def expanded_defaults(compiler: Path, root: Path) -> None:
    path = root / "expanded.aoo"
    prefix = '''u32 f(~u32 a, ~u32 b := 8) => a;
void r<type... Ts>(Ts... xs) { ...f(xs as u32, auto); }
void sized<type T>(T x, usize scale := T:type:size) {}
void varied<type... Ts>(Ts... xs) { ...sized<Ts>(xs, auto); }
void c<type T, usize Value := 8>(T x) {}
void cSized<type T, usize Value := T:type:size>(T x) {}
void arguments<type... Ts>(Ts... xs) { ...c<Ts, auto>(xs); ...cSized<Ts, auto>(xs); }
'''
    with server(compiler, root, capabilities=MARKDOWN) as client:
        for version, args in enumerate(("", "1u8", "1u8, 2u16"), 1):
            code = prefix + f"void test() {{ r({args}); varied({args}); arguments({args}); }}"
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not any(issue["severity"] == 1 for issue in issues), repr(issues))
            for snippet, value, parameter in (
                ("f(xs as u32, auto)", "8", "b"), ("sized<Ts>(xs, auto)", "T:type:size", "scale"),
                ("c<Ts, auto>", "8", "Value"), ("cSized<Ts, auto>", "T:type:size", "Value"),
            ):
                offset = code.index(snippet) + snippet.index("auto")
                answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset))
                text = hover_text(answer)
                if not args:
                    check("(default) auto" in text and "Uses the default value" in text, text)
                else:
                    check(f"(default) auto = {value}" in text and f"parameter `{parameter}`" in text, text)
                    if version == 3 and value == "T:type:size":
                        check("auto = 1" not in text and "auto = 2" not in text, text)


def container_contexts(compiler: Path) -> None:
    path = ROOT / "std/container/array.aoo"
    code = path.read_text("utf-8")
    with server(compiler, ROOT, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        exact(client, path, code, "auto! result = Array<T>:new()", "auto", "auto = Array<T>")
        std = ROOT / "std/std.aoo"
        clone = next(i for i, line in enumerate(std.read_text("utf-8").splitlines(), 1) if "trait Clone" in line)
        exact(client, path, code, "result.append(self[..])", "append",
              "void Array<T>:append(self!, T[] items) if canCopy<T>",
              f"Copies the elements of `items`, using [`std:Clone`]({std.as_uri()}#L{clone}) in preference to `dup`.\n\n"
              "The source may be a slice into this array. Growth invalidates pointers and slices.\n\n"
              "Panics on capacity overflow or allocation failure.\n\n"
              "```aoo\n"
              "import std:container:Array;\n"
              "Array<u8>! bytes = Array<u8>:new();\n"
              'bytes.append("ab");\n'
              'bytes.append("cd");\n'
              "if (bytes.len() != 4 || bytes[3] != 'd') return 1;\n"
              "```")
        exact(client, path, code, "result.append(self[..])", "[", "T[] Array<T>:op[..](self, usize..usize range)",
              "Borrows a slice within the current length. Panics on an invalid range.")
        copy = ROOT / "std/internal/copy.aoo"
        copy_code = copy.read_text("utf-8")
        client.open(copy, copy_code)
        check(not client.diagnostics(copy), "copy helpers have diagnostics")
        exact(client, copy, copy_code, "else if (Clone in T)", "in", "Clone in T = false if (T = u8)")
        client.close(copy)
        exact(client, path, code, "yield self.storage.ptr() + i", "+",
              "u8!* u8!*:op+(self, usize other) if (T = u8)", "Built-in operator.")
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
        path = ROOT / "std/text/string.aoo"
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
    with server(compiler, ROOT, [shared_ptr_program(ROOT)], capabilities=MARKDOWN) as client:
        path = ROOT / "tests/examples/shared_ptr.aoo"
        code = path.read_text("utf-8")
        client.open(path, code)
        exact(client, path, code, "if (auto cb = self.cb)", "auto", "auto = ControlBlock<T>!*")
        exact(client, path, code, "auto cb = self.cb else", "auto", "auto = ControlBlock<T>!*")