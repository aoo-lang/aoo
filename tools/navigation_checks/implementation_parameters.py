from __future__ import annotations

from pathlib import Path
import re

from lsp_checks.client import Client, server
from test_frontend import ROOT, check

from .support import MARKDOWN, Token, definition, exact, hover_sections_text, point, span, token_map


def check_binding(client: Client, path: Path, code: str, tokens: dict[tuple[int, int], Token],
                  name: str, signature: str, kind: str, declaration: int, uses: list[int]) -> None:
    document = {"uri": path.as_uri()}
    declared = {"uri": path.as_uri(), "range": span(code, declaration, name)}
    locations = [span(code, at, name) for at in (declaration, *uses)]
    for at in (declaration, *uses):
        pos = point(code, at)
        expected = Token(name, kind, at == declaration)
        check(tokens.get((pos["line"], pos["character"])) == expected, f"{name} at {pos}: {tokens.get((pos['line'], pos['character']))}")
        found = client.request("textDocument/hover", textDocument=document, position=pos)
        check(found == {"range": span(code, at, name), "contents": [f"```aoo\n{signature}\n```"]}, repr(found))
        for offset in (at, at + len(name)):
            check(definition(client, path.as_uri(), code, offset) == declared, f"{name} at {offset} lost its declaration")
        refs = client.request("textDocument/references", textDocument=document, position=pos, context={"includeDeclaration": True})
        check(len(refs) == len(locations) and all({"uri": path.as_uri(), "range": loc} in refs for loc in locations), f"{name}: {refs}")
        highlights = client.request("textDocument/documentHighlight", textDocument=document, position=pos)
        check(len(highlights) == len(locations) and all({"range": loc, "kind": 1} in highlights for loc in locations), f"{name}: {highlights}")


def implementation_target_parameters(compiler: Path, root: Path) -> None:
    code = """\
module parameter_editor;
public type Wrapper<type V> {}
type Numbered<usize V> {}

trait Size { usize bytes(); }
trait Size in u8[usize Length] if Length > 0 { usize bytes() => Length; }
trait Size in u16[usize SpareLength] { usize bytes() => 0; }
trait Size in type Element[1] { usize bytes() => Element:type:size; }
trait Size in type SpareElement[0] { usize bytes() => 0; }

trait SliceSize { usize bytes(); }
trait SliceSize in type Unit[] if Unit:type:size > 0 { usize bytes() => Unit:type:size; }
trait IgnoreSlice {}
trait IgnoreSlice in type SpareUnit[] {}

trait PointerSize { usize bytes(); }
trait PointerSize in type Pointee* if Pointee:type:size > 0 { usize bytes() => Pointee:type:size; }
trait PointerSize in type SparePointee*? { usize bytes() => 0; }

trait PipeSize { usize bytes(); }
trait PipeSize in type Yielded~>type Returned if Yielded == Returned {
    usize bytes() => Yielded:type:size + Returned:type:size;
}
trait IgnorePipe {}
trait IgnorePipe in type SpareYielded~>type SpareReturned {}

trait Into<type V> { usize bytes(); }
trait Into<Target> in module:Wrapper<type Target> if Target:type:size > 0 { usize bytes() => Target:type:size; }
trait IgnoreWrapper {}
trait IgnoreWrapper in Wrapper<type SpareTarget> {}
trait Nested<type V> {}
trait Nested<Deep> in Wrapper<type Deep*[]> {}
trait IgnoreNested {}
trait IgnoreNested in Wrapper<type SpareDeep*[]> {}
trait Size in Numbered<usize Dimension> if Dimension > 0 { usize bytes() => Dimension; }
trait IgnoreNumbered {}
trait IgnoreNumbered in Numbered<usize SpareDimension> {}

trait Source<type V> { void tick(self); }
trait Source<Wrapped> in Source<type Wrapped>*;
trait IgnoreSource {}
trait IgnoreSource in Source<type SpareWrapped>* {}

void unrelated<usize Length>() {}
"""
    path = root / "implementation-parameters.aoo"
    path.write_text(code, encoding="utf8")
    program = {"name": "implementation parameters", "arguments": ["--no-std", path.name]}
    used = {
        "Length": 2, "Element": 1, "Unit": 2, "Pointee": 2, "Yielded": 2, "Returned": 2,
        "Target": 3, "Deep": 1, "Dimension": 2, "Wrapped": 1,
    }
    unused = ("SpareLength", "SpareElement", "SpareUnit", "SparePointee", "SpareYielded", "SpareReturned",
              "SpareTarget", "SpareDeep", "SpareDimension", "SpareWrapped")
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, code)
        diagnostics = client.diagnostics(path)
        check(not diagnostics, repr(diagnostics))
        tokens = token_map(client, path.as_uri(), code)
        for name in (*used, *unused):
            value = name in {"Length", "SpareLength", "Dimension", "SpareDimension"}
            parameter = f"usize {name}" if value else f"type {name}"
            site = code.index(parameter) + parameter.index(name)
            limit = code.index("void unrelated")
            uses = [match.start() for match in re.finditer(rf"\b{name}\b", code[:limit]) if match.start() != site]
            check(len(uses) == used.get(name, 0), f"{name}: {uses}")
            check_binding(client, path, code, tokens, name, f"(comptime) {parameter}" if value else parameter,
                          "aooConstant" if value else "typeParameter", site, uses)
    print("implementation target parameters and scope, with and without uses")


def implementation_instance_hovers(compiler: Path, root: Path) -> None:
    base = """\
type Box<type T> { public T v; }
trait Tx { u8[] a(self); u8 b(self); }
trait Tx in type Byte[] if Byte == u8 || Byte == u8! {
    u8[] a(self) => self as u8[];
    u8 b(self) { auto first = self[0]; u16 w = first as u16; return first + 1; }
}
trait Ty { u8[] c(self); }
trait Ty in u8[usize N] { u8[] c(self) => self[..] as u8[]; }
trait Tz { u16 d(self); }
trait Tz in Box<type T> if T == u8 || T == u16 { u16 d(self) => self.v as u16; }
"""
    uses = (
        "void one(u8[] slice, u8[2] array, Box<u8> box) { Tx:a(slice); Tx:b(slice); Ty:c(array); Tz:d(box); }\n",
        "void two(u8![] slice, u8[3] array, Box<u16> box) { Tx:a(slice); Tx:b(slice); Ty:c(array); Tz:d(box); }\n",
    )
    path = root / "implementation-instance-hovers.aoo"
    path.write_text(base, encoding="utf8")
    document = {"uri": path.as_uri()}
    program = {"name": "implementation instances", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN, stdio=True) as client:
        client.open(path, base)
        for count in range(len(uses) + 1):
            code = base + "".join(uses[:count])
            if count:
                client.edit(path, count + 1, code)
            check(not [issue for issue in client.diagnostics(path, count + 1) if issue["severity"] == 1], code)
            for snippet, word, conditions in (
                ("self as u8[]", "as", ("Byte = u8", "Byte = u8!")),
                ("self[0]", "[", ("Byte = u8", "Byte = u8!")),
                ("first as u16", "as", ("Byte = u8", "Byte = u8!")),
                ("first + 1", "+", ("Byte = u8", "Byte = u8!")),
                ("self[..] as u8[]", "as", ("N = 2", "N = 3")),
                ("self.v as u16", "as", ("T = u8", "T = u16")),
            ):
                at = code.index(snippet) + snippet.index(word)
                answer = client.request("textDocument/hover", textDocument=document, position=point(code, at))
                display = hover_sections_text(answer) if answer else ""
                check("... and" not in display and display.count("if (") == count, (snippet, count, display))
                for condition in conditions[:count]:
                    check(f"if ({condition})" in display, (snippet, count, display))
                if count:
                    check(":op" in display and "Built-in operator." in display, (snippet, display))

        shapes = """\
type Box<type T> { public T value; }
trait Pointer { void step(self); }
trait Pointer in type Pointee* if Pointee == u8 { void step(self) { auto next = self + 1; } }
trait Pipe { u16 measure(); }
trait Pipe in type Y~>type R {
    u16 measure() { auto width = if (Y == u8 && R == u16) 1u8 else 1u16; return width; }
}
trait Wrapped { void step(self); }
trait Wrapped in Box<type Item>* { void step(self) { auto other = self + 2; } }
type Function<type T> = T(T);
type Closure<type T> = []T(T);
trait Call { u16 widen<type V>(self, V value); }
trait Call in (Function<type A>) { u16 widen<type V>(self, V value) => self(1) + (value as u16); }
trait Closed { u16 widen<type V>(self, V value); }
trait Closed in (Closure<type B>) { u16 widen<type V>(self, V value) => self(2) + (value as u16); }
void use(u8* p, Box<u8>* boxed, u8(u8) f, []u16(u16) c) {
    Pointer:step(p);
    Wrapped:step(boxed);
    (Pipe in u8~>u16):measure();
    Call:widen(f, 1u8);
    Closed:widen(c, 2u16);
}
"""
        client.edit(path, 4, shapes)
        issues = client.diagnostics(path, 4)
        check(not [issue for issue in issues if issue["severity"] == 1], repr(issues))
        for snippet, word, condition in (
            ("self + 1", "+", "Pointee = u8"),
            ("auto width", "auto", "Y = u8, R = u16"),
            ("self + 2", "+", "Item = u8"),
            ("self(1) + (value as u16)", "as", "A = u8, V = u8"),
            ("self(2) + (value as u16)", "as", "B = u16, V = u16"),
        ):
            at = shapes.index(snippet) + snippet.index(word)
            answer = client.request("textDocument/hover", textDocument=document, position=point(shapes, at))
            check(answer and f"if ({condition})" in hover_sections_text(answer), (snippet, answer))
    print("implementation instance hovers for slices, arrays, nominal types, pointers, iterators and callables")


def standard_implementation_instance_hover(compiler: Path, root: Path) -> None:
    path = ROOT / "std" / "text" / "text.aoo"
    code = path.read_text("utf8")
    use = root / "text-instance.aoo"
    use.write_text('import std:text:Text;\nbool checkPrefix(u8[] text) => Text:startsWith(text, "x");\n', encoding="utf8")
    program = {"name": "text implementation", "arguments": [use.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, code)
        check(not client.diagnostics(path), str(path))
        at = code.index("startsWith(self as u8[]") + len("startsWith(self ")
        answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, at))
        display = hover_sections_text(answer) if answer else ""
        check(":op" in display and "if (Byte = u8)" in display and "... and" not in display, display)
    print("standard text slice cast hover")


def implicit_trait_self(compiler: Path, root: Path) -> None:
    code = """\
trait Make {
    type(self)*? next;
    type(self) make();
    type(self) same(self);
    bool allowed() if type(self):type:is_compound;
    usize bytes() => type(self):type:size;
}
trait From<type S> {
    type(self)*? prior;
    type(self) from(S value);
    type(self) sameSource(self);
    bool active() if type(self):type:is_compound;
    usize capacity() { return type(self):type:size; }
}
void constrained<Make T>() {}
void generic<From<u8> T>() {}
type Outside = type(self);
"""
    path = root / "implicit-trait-self.aoo"
    path.write_text(code, encoding="utf8")
    document = {"uri": path.as_uri()}
    program = {"name": "implicit trait self", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, code)
        diagnostics = client.diagnostics(path)
        check(diagnostics and all(issue["range"]["start"]["line"] == point(code, code.index("type Outside"))["line"]
                                  for issue in diagnostics), repr(diagnostics))
        tokens = token_map(client, path.as_uri(), code)
        for trait, hits, explicit, constraint in (
            ("Make", ("type(self)*? next", "type(self) make", "bool allowed() if type(self)", "usize bytes() => type(self)"),
             "type(self) same(self)", "Make T"),
            ("From<S>", ("type(self)*? prior", "type(self) from", "bool active() if type(self)", "return type(self):type:size"),
             "type(self) sameSource(self)", "From<u8> T"),
        ):
            name = trait.split("<")[0]
            owner = code.index(f"trait {name}") + len("trait ")
            target = {"uri": path.as_uri(), "range": span(code, owner, name)}
            for hit in hits:
                offset = code.index(hit) + hit.index("self")
                position = point(code, offset)
                exact(client, path, code, hit, "self", f"{trait} type(self)")
                check(tokens[position["line"], position["character"]] == Token("self", "aooSelf", False), f"{hit}: {tokens}")
                for at in (offset, offset + len("self")):
                    check(definition(client, path.as_uri(), code, at) == target, f"{hit} did not navigate to {name}")
                refs = client.request("textDocument/references", textDocument=document, position=position, context={"includeDeclaration": True})
                check(not refs, f"{hit} was counted as a trait reference: {refs}")
            owner_refs = client.request("textDocument/references", textDocument=document, position=point(code, owner),
                                        context={"includeDeclaration": True})
            check(len(owner_refs) == 2 and target in owner_refs
                  and {"uri": path.as_uri(), "range": span(code, code.index(constraint), name)} in owner_refs, repr(owner_refs))
            exact(client, path, code, explicit, "self", f"(view) {trait} self")
            receiver = code.index(explicit) + explicit.rindex("self")
            check(definition(client, path.as_uri(), code, code.index(explicit) + len("type(")) == {
                "uri": path.as_uri(), "range": span(code, receiver, "self"),
            }, f"{explicit} lost its receiver binding")
        outside = code.rindex("self")
        check(definition(client, path.as_uri(), code, outside) is None, "type(self) outside a trait gained a definition")
        check(client.request("textDocument/hover", textDocument=document, position=point(code, outside)) is None,
              "type(self) outside a trait gained a hover")
    print("implicit trait self in signatures, fields, conditions and defaults, with explicit and invalid controls")


def standard_implementation_parameters(compiler: Path, root: Path) -> None:
    for filename, checks in (
        ("hash.aoo", [("in u8[usize N]", "N", "(comptime) usize N", "aooConstant", "usize N")]),
        ("format/primitives.aoo", [("in u8[usize N]", "N", "(comptime) usize N", "aooConstant", "usize N")]),
        ("json/conversion.aoo", [
            ("Result<type(self), JsonError> fromJson", "self", "FromJson type(self)", "aooSelf", "trait FromJson"),
            ("Option<type(self):enum:TagType> choose", "self", "JsonVariant type(self)", "aooSelf", "trait JsonVariant"),
        ]),
    ):
        path = ROOT / "std" / filename
        code = path.read_text("utf8")
        with server(compiler, root, capabilities=MARKDOWN) as client:
            client.open(path, code)
            check(not client.diagnostics(path), filename)
            tokens = token_map(client, path.as_uri(), code)
            for snippet, word, signature, kind, declaration in checks:
                at = code.index(snippet) + snippet.index(word)
                declared = code.index(declaration) + declaration.rindex(" ") + 1
                pos = point(code, at)
                exact(client, path, code, snippet, word, signature)
                check(tokens[pos["line"], pos["character"]] == Token(word, kind, at == declared), f"{filename}: {pos}")
                target = declaration.split()[-1]
                check(definition(client, path.as_uri(), code, at) == {"uri": path.as_uri(), "range": span(code, declared, target)}, filename)
    print("four standard library implementation parameter and trait self sites")