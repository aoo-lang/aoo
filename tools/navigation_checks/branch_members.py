from __future__ import annotations

from pathlib import Path

from lsp_checks.client import Client, server
from test_frontend import ROOT, check

from .support import MARKDOWN, definition, point, span, token_map


DECLARATIONS = """\
trait Show { void show(self); }
trait Any = Show | Show* | Show!*;
type Box { public i32 x; public void show(self) {} public Box make() => {x = 1}; }
trait Show in Box { void show(self) {} }
type Cup { public i32 x; }
trait Show in Cup { void show(self) {} }
type Cell<type E> { public E item; }
type Counter { public void bump(self!) {} }
"""


def member_offset(code: str, snippet: str, name: str) -> int:
    return code.index(snippet) + snippet.rindex(name)


def member_result(client: Client, path: Path, code: str, at: int, styles, tokens):
    pos = point(code, at)
    key = (pos["line"], pos["character"])
    hover = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=pos)
    return (hover and hover["contents"], definition(client, path.as_uri(), code, at), tokens.get(key), styles.get(key))


def branch_member_parity(compiler: Path, root: Path) -> None:
    cases = (
        ("Box", "Show", "Cup", ".show()", "show", ""),
        ("Cup", "Show", "Box", ".show()", "show", ""),
        ("Show*", "type", "Show!*", "->show()", "show", ""),
        ("Show!*", "type", "Show*", "->show()", "show", ""),
        ("Cell<u8>", "type", "Cell<i32>", ".item", "item", ""),
        ("Counter", "type", "i32", ".bump()", "bump", "!"),
    )
    path = root / "parity.aoo"
    document = {"uri": path.as_uri()}
    program = {"name": "branch member parity", "arguments": ["--no-std", path.name]}
    for subject, constraint, alternate, access, name, mut in cases:
        statement = f"auto item = {{}}{access};" if name == "item" else f"{{}}{access};"
        plain = statement.format("ordinary")
        narrowed = statement.format("value")
        condition = "T == Show* || T == Show!*" if subject == "Show*" else f"T == {subject}"
        original = DECLARATIONS + (
            f"void plain({subject}{mut} ordinary) {{ {plain} }}\n"
            f"void branch<{constraint} T>(T{mut} value) {{ if {condition} {{ {narrowed} }} }}\n"
        )
        one = f"void one({subject}{mut} sample) {{ branch(sample{mut}); }}\n"
        two = one + f"void two({alternate}{mut} sample) {{ branch(sample{mut}); }}\n"
        path.write_text(original, encoding="utf8")
        with server(compiler, root, [program], capabilities=MARKDOWN) as client:
            client.open(path, original)
            for version, extra in enumerate(("", one, two, ""), 1):
                code = original + extra
                if version > 1:
                    client.edit(path, version, code)
                diagnostics = client.diagnostics(path, version)
                check(not diagnostics, f"{subject}, version {version}: {diagnostics}")
                styles = {}
                marked = token_map(client, path.as_uri(), code, styles)
                ordinary_at = member_offset(code, plain, name)
                branch_at = member_offset(code, narrowed, name)
                expected = member_result(client, path, code, ordinary_at, styles, marked)
                actual = member_result(client, path, code, branch_at, styles, marked)
                check(expected[0] and expected[1] and expected[2], f"{subject}: missing ordinary result {expected}")
                check(actual == expected, f"{subject}, version {version}: {actual} != {expected}")
                if mut:
                    check("aooModification" in actual[3], repr(actual))
                refs = client.request("textDocument/references", textDocument=document, position=point(code, branch_at),
                                      context={"includeDeclaration": True})
                highlights = client.request("textDocument/documentHighlight", textDocument=document, position=point(code, branch_at))
                for at in (ordinary_at, branch_at):
                    location = span(code, at, name)
                    check({"uri": path.as_uri(), "range": location} in refs, f"{subject}: {refs}")
                    check(any(item["range"] == location for item in highlights), f"{subject}: {highlights}")
    print("6 receiver types match ordinary members before, during and after instantiation")


def branch_member_conditions(compiler: Path, root: Path) -> None:
    code = DECLARATIONS + """\
void conditions<Show T>(T value, i32 n) {
    value.show(); // outside
    if (Box == T) { value.show(); /* reversed */ }
    if T == Box && n > 0 { value.show(); /* conjunction */ }
    if n > 0 && T == Box { value.show(); /* right conjunct */ }
    if ((T) == (Box)) { value.show(); /* grouped */ }
    if T == Box || T == Box { value.show(); /* common */ }
    if T == Box || n > 0 { value.show(); /* loose */ }
    if T != Box { value.show(); /* unequal */ }
    if !(T == Box) { value.show(); /* negated */ }
    if Show in T { value.show(); /* query */ }
    if type(value) == Box { value.show(); /* type query */ }
    if T == Box { value.show(); /* matched */ }
    else if T == Cup { value.show(); /* own condition */ }
    else { value.show(); /* otherwise */ }
    if T == Box {
        if T == Cup { value.show(); /* inner */ }
        if n > 0 { value.show(); /* enclosing */ }
        auto showCaptured = [value] void() { value.show(); /* captured */ };
        auto showCopied = [auto captured = dup value] void() { captured.show(); /* capture initializer */ };
        auto other = dup value;
        other.show(); /* copied */
    }
}
void another<Show T>(T value) { value.show(); /* independent */ }
i32 byValue<type T>(T item) => if (T == Box) item.x /* value branch */ else 0;
void pointer<type T>(T* item) { if T == Box { auto p = item->x; /* pointee */ } }
void path<type T>() { if T == Box { auto made = T:make(); /* type path */ } }
void arrows<Any T>(T item) { if T == Show* || T == Show!* { item->show(); /* arrow union */ } }
void wrong<Any T>(T item) {
    if T == Show* { item.show(); /* missing arrow */ }
    if T == Box { item->show(); /* extra arrow */ }
    if T == Show*? { item->show(); /* nullable */ }
}
void recursive<type T>(T item) { if T == Cell<T> { auto a = item.item; /* self argument */ } }
void circular<type T, type U>(T value) { if T == U { if U == T { value.show(); /* cycle */ } } }
type Conditional<type E> {}
trait Show in Conditional<type E> if E == i32 { void show(self) {} }
void conditional<type T>(T value) { if T == Conditional<i32> { value.show(); /* conditional impl */ } }
"""
    path = root / "conditions.aoo"
    path.write_text(code, encoding="utf8")
    program = {"name": "branch conditions", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, code)
        diagnostics = client.diagnostics(path)
        check(not [item for item in diagnostics if item["code"].startswith("parse.")], repr(diagnostics))
        for name, declaration, uses in (
            ("show", "trait Show { void show", ("outside", "loose", "unequal", "negated", "query", "type query", "otherwise", "independent", "arrow union")),
            ("show", "public void show", ("reversed", "conjunction", "right conjunct", "grouped", "common", "matched", "enclosing", "captured", "capture initializer", "copied")),
            ("show", "trait Show in Cup { void show", ("own condition", "inner")),
            ("x", "public i32 x", ("value branch", "pointee")),
            ("make", "public Box make", ("type path",)),
            ("item", "public E item", ("self argument",)),
            ("show", "", ("missing arrow", "extra arrow", "nullable", "cycle", "conditional impl")),
        ):
            target = None if not declaration else {
                "uri": path.as_uri(), "range": span(code, member_offset(code, declaration, name), name),
            }
            for label in uses:
                comment = code.index(f"/* {label} */" if label != "outside" else "// outside")
                at = code.rindex(name, 0, comment)
                found = definition(client, path.as_uri(), code, at)
                check(found == target, f"{label}: {found} != {target}")
        operand = code.index("value.show(); /* matched */")
        hover = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, operand))
        check(any("T value" in block for block in hover["contents"]), repr(hover))
        for name, contents in (
            ("made", ["```aoo\n(local) auto made\n```"]),
            ("other", ["```aoo\n(local) auto other\n```", "```aoo\nauto = T\n```"]),
        ):
            local = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, code.index(f"{name} =")))
            check(local and local["contents"] == contents, repr(local))
    print("branch conditions, receiver forms, nested scopes and cycles")


def branch_member_disagreement(compiler: Path, root: Path) -> None:
    code = DECLARATIONS + """\
void branch<Show T>(T value) { if T == Box || T == Cup { value.show(); } }
"""
    path = root / "disagreement.aoo"
    path.write_text(code, encoding="utf8")
    program = {"name": "different branch members", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, code)
        offset = member_offset(code, "value.show", "show")
        targets = [{"uri": path.as_uri(), "range": span(code, member_offset(code, snippet, "show"), "show")}
                   for snippet in ("public void show", "trait Show in Cup { void show")]
        one = "void first(Box x) { branch(x); }\n"
        both = one + "void second(Cup x) { branch(x); }\n"
        for version, extra, expected in ((1, "", targets), (2, one, targets[:1]), (3, both, targets), (4, "", targets)):
            text = code + extra
            if version > 1:
                client.edit(path, version, text)
            check(not client.diagnostics(path, version), f"version {version} has diagnostics")
            found = definition(client, path.as_uri(), text, offset)
            locations = found if isinstance(found, list) else [found] if found else []
            check(len(locations) == len(expected) and all(location in locations for location in expected), f"version {version}: {found}")
    print("different branch members follow observed instances or written conditions")


def standard_branch_members(compiler: Path, root: Path) -> None:
    cases = (
        ("io/byte_sink.aoo", "value->format_dyn((*out)!", "format_dyn", "format/display.aoo", "void format_dyn"),
        ("io/byte_sink.aoo", "value->format_dyn(formatter!", "format_dyn", "format/display.aoo", "void format_dyn"),
        ("json/conversion.aoo", "if (T == Json) return value.clone", "clone", "json/value.aoo", "Json clone"),
        ("json/conversion.aoo", "if (T == String) return Text(value.clone", "clone", "text/string.aoo", "String clone"),
    )
    for source, snippet, name, target, declaration in cases:
        path = ROOT / "std" / source
        code = path.read_text("utf8")
        target_path = ROOT / "std" / target
        target_code = target_path.read_text("utf8")
        at = member_offset(code, snippet, name)
        target_at = member_offset(target_code, declaration, name)
        with server(compiler, root, capabilities=MARKDOWN) as client:
            client.open(path, code)
            check(not client.diagnostics(path), source)
            styles = {}
            marked = token_map(client, path.as_uri(), code, styles)
            hover, target, token, _ = member_result(client, path, code, at, styles, marked)
            expected = {"uri": target_path.as_uri(), "range": span(target_code, target_at, name)}
            check(hover and token and target == expected, f"{source}: {hover}, {token}, {target} != {expected}")
    print("four standard library member uses")

def branch_parameter_candidates(compiler: Path, root: Path) -> None:
    source = DECLARATIONS + """\
void original<Show T>(T value) { value.show(); /* original */ }
void same<Show T, type U>(T value) { if T == U { value.show(); /* same */ } }
void both<Show T, Show U>(T value) { if T == U { value.show(); /* both */ } }
void outer<type T, type U>(T value) { if T == Box { if T == U { auto a = value.x; /* outer */ } } }
void either<Show T, Show U>(T value) { if T == Box || T == U { value.show(); /* either */ } }
void resolved<type T, type U>(T value) { if U == Box && T == U { auto a = value.x; /* resolved */ } }
void reversed<type T, type U>(T value) { if T == U && U == Box { auto a = value.x; /* reversed */ } }
void cycle<Show T, Show U>(T value) { if T == U { if U == T { value.show(); /* cycle */ } } }
void path<type T, type U>() { if T == Box { if T == U { auto a = T:make(); /* path */ } } }
void concrete(Box value) { auto a = value.x; /* concrete */ }
"""
    calls = """\
void observe(Box value) {
    original(value); same<Box, Box>(value); both<Box, Box>(value); outer<Box, Box>(value);
    either<Box, Box>(value); resolved<Box, Box>(value); reversed<Box, Box>(value);
    cycle<Box, Box>(value); path<Box, Box>();
}
"""
    path = root / "parameter-conditions.aoo"
    path.write_text(source, encoding="utf8")
    program = {"name": "parameter conditions", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, code in enumerate((source, source + calls), 1):
            if version > 1:
                client.edit(path, version, code)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            styles = {}
            marked = token_map(client, path.as_uri(), code, styles)

            def member(label, name):
                at = code.rindex(name, 0, code.index(f"/* {label} */"))
                return member_result(client, path, code, at, styles, marked)

            show = member("original", "show")
            for label in ("same", "both", "either", "cycle"):
                check(member(label, "show") == show, f"{label}: {member(label, 'show')} != {show}")
            field = member("concrete", "x")
            for label in ("outer", "resolved", "reversed"):
                check(member(label, "x") == field, f"{label}: {member(label, 'x')} != {field}")
            at = code.rindex("make", 0, code.index("/* path */"))
            check(definition(client, path.as_uri(), code, at) == {
                "uri": path.as_uri(), "range": span(code, member_offset(code, "public Box make", "make"), "make"),
            }, "path lost the enclosing condition")


def branch_projected_receivers(compiler: Path, root: Path) -> None:
    source = DECLARATIONS + """\
type Middle { public Box b; }
type Pair { public Middle a; public Box[] items; }
type Wrap<type E> { public Cell<E> data; }
void inspect(Box value) {}
type PlainOuter {
    public Box value;
    public i32 go(self) { return self.value.x /* plain self */; }
}
type Outer<type T> {
    public T value;
    public i32 go(self) { if T == Box { return self.value.x /* self */; } return 0; }
}
void ordinary(Pair! value, Pair* ptr, Box[2] array, Box[] slice, Cell<Box> cell, Wrap<Box> wrap) {
    value.a.b.x /* plain fields */ = 5;
    ptr->a.b.show() /* plain arrow */;
    auto aa = array[0].x /* plain array */;
    auto bb = slice[0].x /* plain slice */;
    for auto av in array { auto a = av.x /* plain array loop */; }
    for auto sv in slice { auto b = sv.x /* plain slice loop */; }
    auto cc = value.items[0].x /* plain combined */;
    auto dd = cell.item.x /* plain substitution */;
    auto ee = wrap.data.item.x /* plain nested */;
    inspect(wrap.data.item /* plain generic field */);
}
void branch<type T, type X, type C, type N>(T! value, T* ptr, X[2] array, X[] slice, C cell, N wrap) {
    if T == Pair {
        value.a.b.x /* fields */ = 5;
        ptr->a.b.show() /* arrow */;
        auto cc = value.items[0].x /* combined */;
    }
    if X == Box {
        auto aa = array[0].x /* array */;
        auto bb = slice[0].x /* slice */;
        for auto av in array { auto a = av.x /* array loop */; }
        for auto sv in slice { auto b = sv.x /* slice loop */; }
    }
    if C == Cell<Box> { auto dd = cell.item.x /* substitution */; }
    if N == Wrap<Box> {
        auto ee = wrap.data.item.x /* nested */;
        inspect(wrap.data.item /* generic field */);
    }
}
"""
    calls = """\
void observe(Pair! p, Pair* ptr, Box[2] arr, Box[] slice, Cell<Box> c, Wrap<Box> w, Outer<Box> outer) {
    branch(p!, ptr, arr, slice, c, w);
    outer.go();
}
"""
    alternate = """\
void alternate(Pair! p, Pair* ptr, Cup[2] arr, Cup[] slice, Cell<Cup> c, Wrap<Cup> w, Outer<Cup> outer) {
    branch(p!, ptr, arr, slice, c, w);
    outer.go();
}
"""
    path = root / "projected-receivers.aoo"
    path.write_text(source, encoding="utf8")
    document = {"uri": path.as_uri()}
    program = {"name": "projected receivers", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, code in enumerate((source, source + calls, source + calls + alternate), 1):
            if version > 1:
                client.edit(path, version, code)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            styles = {}
            marked = token_map(client, path.as_uri(), code, styles)
            for label, name in (
                ("fields", "x"), ("arrow", "show"), ("array", "x"), ("slice", "x"),
                ("array loop", "x"), ("slice loop", "x"), ("combined", "x"), ("substitution", "x"),
                ("nested", "x"), ("generic field", "item"), ("self", "x"),
            ):
                ordinary = code.rindex(name, 0, code.index(f"/* plain {label} */"))
                branch = code.rindex(name, 0, code.index(f"/* {label} */"))
                expected = member_result(client, path, code, ordinary, styles, marked)
                actual = member_result(client, path, code, branch, styles, marked)
                check(expected[0] and expected[1] and expected[2], f"{label}: {expected}")
                check(actual == expected, f"{label}, version {version}: {actual} != {expected}")
                if label == "fields":
                    check("aooModification" in actual[3], repr(actual))
                refs = client.request("textDocument/references", textDocument=document, position=point(code, branch),
                                      context={"includeDeclaration": True})
                highlights = client.request("textDocument/documentHighlight", textDocument=document, position=point(code, branch))
                for at in (ordinary, branch):
                    location = span(code, at, name)
                    check({"uri": path.as_uri(), "range": location} in refs, f"{label}: {refs}")
                    check(any(item["range"] == location for item in highlights), f"{label}: {highlights}")
            at = code.index("av.x", code.index("void branch<"))
            binding = client.request("textDocument/hover", textDocument=document, position=point(code, at))
            check(binding and binding["contents"][0] == "```aoo\n(view) auto av\n```", repr(binding))

def branch_other_receivers(compiler: Path, root: Path) -> None:
    source = """\
type Box { public i32 x; }
type Bag {
    public Box item;
    Box* op[](self, usize i) => &self.item;
    Box*~>void op in(self) { yield &self.item; }
}
type Maker<type T> { public T* item; public T* get(self) => self.item; }
T* same<type T>(T* value) => value;
void other<type T, type S>(T* item, Maker<T> m, S bag, T~>void iterator, i32 n) {
    if T == Box {
        auto a = same(item)->x /* function */;
        auto b = m.get()->x /* method */;
        auto c = (if (n > 0) item else m.item)->x /* if */;
        auto d = (match n {0 => item; else => m.item;})->x /* match */;
        for auto v in iterator { auto e = v.x /* iterator */; }
    }
    if S == Bag {
        auto f = bag[0].x /* custom index */;
        for auto v in bag { auto g = v.x /* custom iteration */; }
    }
}
"""
    calls = """\
Box~>void elements() { yield Box {x = 1}; }
void observe(Box* item, Maker<Box> m, Bag bag) { other(item, m, bag, elements(), 0); }
"""
    path = root / "other-receivers.aoo"
    path.write_text(source, encoding="utf8")
    program = {"name": "other receivers", "arguments": ["--no-std", path.name]}
    target = {"uri": path.as_uri(), "range": span(source, source.index("x;"), "x")}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, code in enumerate((source, source + calls), 1):
            if version > 1:
                client.edit(path, version, code)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            styles = {}
            marked = token_map(client, path.as_uri(), code, styles)
            for label in ("function", "method", "if", "match", "iterator", "custom index", "custom iteration"):
                at = code.rindex("x", 0, code.index(f"/* {label} */"))
                found = member_result(client, path, code, at, styles, marked)
                if version == 1:
                    check(found == (None, None, None, None), f"{label}: {found}")
                else:
                    check(found[0] == ["```aoo\n(field) i32 Box:x if (T = Box, S = Bag)\n```"] and found[1] == target,
                          f"{label}: {found}")

IF_POINTER_CASES = (
    ("pointer", "void", "T*? maybe",
     "if T == Box { if auto z = maybe { i32 r = z->x /* pointer */; } }",
     "if auto z = maybe { i32 r = z->x /* plain pointer */; }"),
    ("whole", "void", "T maybe",
     "if T == Box*? { if auto z = maybe { i32 r = z->x /* whole */; } }",
     "if auto z = maybe { i32 r = z->x /* plain whole */; }"),
    ("field", "void", "T* value",
     "if T == Box { if auto z = value->next { i32 r = z->x /* field */; } }",
     "if auto z = value->next { i32 r = z->x /* plain field */; }"),
    ("valued", "i32", "T*? maybe",
     "if T == Box { return if (auto z = maybe) z->x /* valued */ else 0; } return 1;",
     "return if (auto z = maybe) z->x /* plain valued */ else 0;"),
    ("outside", "void", "T*? maybe",
     "if auto z = maybe { if T == Box { i32 r = z->x /* outside */; } }",
     "if auto z = maybe { i32 r = z->x /* plain outside */; }"),
    ("changed", "void", "T!*? maybe",
     "if T == Box { if auto z = maybe { z->bump() /* changed method */; z->x /* changed field */ = 1; } }",
     "if auto z = maybe { z->bump() /* plain changed method */; z->x /* plain changed field */ = 1; }"),
    ("copied", "void", "T*? maybe",
     "if T == Box { if auto z = maybe { auto y = z; i32 r = y->x /* copied */; } }",
     "if auto z = maybe { auto y = z; i32 r = y->x /* plain copied */; }"),
    ("captured", "void", "T*? maybe",
     "if T == Box { if auto z = maybe { auto f = [z] i32() => z->x /* captured */; } }",
     "if auto z = maybe { auto f = [z] i32() => z->x /* plain captured */; }"),
)
IF_POINTER_MEMBERS = (
    ("pointer", "x"), ("whole", "x"), ("field", "x"), ("valued", "x"),
    ("outside", "x"), ("changed method", "bump"), ("changed field", "x"),
    ("copied", "x"), ("captured", "x"),
)
IF_POINTER_SOURCE = "type Box { public i32 x; public Box*? next; public void bump(self!) {} }\ntype Other {}\n"
for name, returns, parameter, generic, plain in IF_POINTER_CASES:
    concrete = "Box*? maybe" if name == "whole" else parameter.replace("T", "Box")
    IF_POINTER_SOURCE += f"{returns} {name}<type T>({parameter}) {{ {generic} }}\n"
    IF_POINTER_SOURCE += f"{returns} {name}Plain({concrete}) {{ {plain} }}\n"
IF_POINTER_CALLS = """\
void observe(Box*? maybe, Box* value, Box!*? writable) {
    pointer(maybe); whole(maybe); field(value); valued(maybe);
    outside(maybe); changed(writable); copied(maybe); captured(maybe);
}
"""
IF_POINTER_ALTERNATE = IF_POINTER_CALLS.replace("observe", "alternate").replace("Box", "Other")

IF_FALLBACK_SOURCE = """\
type Box { public i32 x; }
enum Got<type V> { Some(V), else: None }
void whole<type T>(~T value) { if T == Got<Box*> { if auto z = value { i32 r = z->x /* whole */; } } }
void part<type T>(~Got<T*> value) { if T == Box { if auto z = value { i32 r = z->x /* part */; } } }
void mixed<type T>(~T value) { if T == Box*? || T == Got<Box*> { if auto z = value { i32 r = z->x /* mixed */; } } }
void pointers<type T>(T value) { if T == Box*? || T == Box!*? { if auto z = value { i32 r = z->x /* pointers */; } } }
void loop<type T>(T*? maybe) { if T == Box { for auto z = maybe { i32 r = z->x /* loop */; break; } } }
void otherwise<type T>(T*? maybe) { if T == Box { auto z = maybe else return; i32 r = z->x /* else */; } }
void written<type T>(T*? maybe) { if T == Box { if T* z = maybe { i32 r = z->x /* written */; } } }
"""
IF_FALLBACK_CALLS = """\
void observe(Box*? maybe, ~Got<Box*> some, ~Got<Box*> other) {
    whole(~some); part(~other); mixed(maybe); pointers(maybe); loop(maybe); otherwise(maybe); written(maybe);
}
"""
IF_NULLABLE_ACCESS = "void invalid<type T>(T*? maybe) { if T == Box { i32 r = maybe->x /* invalid */; } }\n"


def branch_if_declaration_receivers(compiler: Path, root: Path) -> None:
    path = root / "if-pointer.aoo"
    path.write_text(IF_POINTER_SOURCE, encoding="utf8")
    document = {"uri": path.as_uri()}
    program = {"name": "if declaration receivers", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, IF_POINTER_SOURCE)
        suffixes = ("", IF_POINTER_CALLS, IF_POINTER_CALLS + IF_POINTER_ALTERNATE)
        for version, suffix in enumerate(suffixes, 1):
            code = IF_POINTER_SOURCE + suffix
            if version > 1:
                client.edit(path, version, code)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            styles = {}
            marked = token_map(client, path.as_uri(), code, styles)

            def locations(at, method, **options):
                return client.request(f"textDocument/{method}", textDocument=document, position=point(code, at), **options)

            for label, name in IF_POINTER_MEMBERS:
                ordinary = code.rindex(name, 0, code.index(f"/* plain {label} */"))
                branch = code.rindex(name, 0, code.index(f"/* {label} */"))
                expected = member_result(client, path, code, ordinary, styles, marked)
                actual = member_result(client, path, code, branch, styles, marked)
                check(expected[0] and expected[1] and expected[2], f"{label}: {expected}")
                check(actual == expected, f"{label}, version {version}: {actual} != {expected}")
                if label.startswith("changed"):
                    check("aooModification" in actual[3], f"{label}: {actual}")
                for method, options in (("references", {"context": {"includeDeclaration": True}}), ("documentHighlight", {})):
                    found = locations(branch, method, **options)
                    check(found == locations(ordinary, method, **options), f"{label} {method}: {found}")
                    for at in (ordinary, branch):
                        check(any(location["range"] == span(code, at, name) for location in found),
                              f"{label} {method}: {found}")


def branch_if_declaration_fallback(compiler: Path, root: Path) -> None:
    path = root / "if-fallback.aoo"
    path.write_text(IF_FALLBACK_SOURCE, encoding="utf8")
    document = {"uri": path.as_uri()}
    program = {"name": "if declaration fallbacks", "arguments": ["--no-std", path.name]}
    source = IF_FALLBACK_SOURCE
    target = {"uri": path.as_uri(), "range": span(source, source.index("x;"), "x")}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, suffix in enumerate(("", IF_FALLBACK_CALLS), 1):
            code = source + suffix
            if version > 1:
                client.edit(path, version, code)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            styles = {}
            marked = token_map(client, path.as_uri(), code, styles)
            for label in ("whole", "part", "mixed", "pointers", "loop", "else", "written"):
                at = code.rindex("x", 0, code.index(f"/* {label} */"))
                hover, jump, token, flags = member_result(client, path, code, at, styles, marked)
                if label in ("pointers", "written"):
                    check((hover, jump) == (["```aoo\n(field) i32 Box:x\n```"], target), f"{label}: {hover}, {jump}")
                elif version == 1:
                    check((hover, jump, token, flags) == (None, None, None, None), f"{label}: {hover}, {jump}")
                elif label in ("whole", "mixed"):
                    check((hover, jump) == (["```aoo\ni32\n```"], None), f"{label}: {hover}, {jump}")
                else:
                    check((hover, jump) == (["```aoo\n(field) i32 Box:x if (T = Box)\n```"], target),
                          f"{label}: {hover}, {jump}")
        code = source + IF_NULLABLE_ACCESS + IF_FALLBACK_CALLS + "void bad(Box*? maybe) { invalid(maybe); }\n"
        client.edit(path, 3, code)
        issues = client.diagnostics(path, 3)
        check(any(d["severity"] == 1 for d in issues), repr(issues))
        styles = {}
        marked = token_map(client, path.as_uri(), code, styles)
        at = code.rindex("x", 0, code.index("/* invalid */"))
        check(member_result(client, path, code, at, styles, marked) == (None, None, None, None), "nullable access resolved")