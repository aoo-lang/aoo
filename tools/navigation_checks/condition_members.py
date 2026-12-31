from __future__ import annotations

from pathlib import Path

from lsp_checks.client import server
from test_frontend import ROOT, check

from .branch_members import DECLARATIONS, member_offset, member_result
from .support import MARKDOWN, Token, definition, exact, hover_text, point, span, token_map


def at_label(code: str, label: str, name: str) -> int:
    return code.rindex(name, 0, code.index(f"/* {label} */"))


def locations(answer):
    return answer if isinstance(answer, list) else [answer] if answer else []


def location(path: Path, code: str, snippet: str, name: str):
    return {"uri": path.as_uri(), "range": span(code, member_offset(code, snippet, name), name)}


def navigation_conditions(compiler: Path, root: Path) -> None:
    library = root / "library.aoo"
    library.write_text("module library; export bool isCell<type T> = CellType in T;\n"
                       "export type CellType<type E> { public E field; }", encoding="utf8")
    path = root / "conditions.aoo"
    source = DECLARATIONS + """\
import library:{isCell, CellType};
trait Read { i32 read(self); }
trait Competing { void show(self); }
trait Read in Box { i32 read(self) => self.x; }
trait Both = Show & Read;
trait Either = Show | Read;
trait Open<type E> { E extract(self); }
trait Open<u8> in Box { u8 extract(self) => 1u8; }
trait Open<u16> in Cup { u16 extract(self) => 1u16; }
type Bag<type E> {
    public E x;
    public Bag<E> make(E x) => {x};
    public void put(self!, E x) {}
}
type Sack<type E> { public E x; public void put(self!, E x) {} }
type ByteBag = Bag<u8>;
type Callable = u8(u8);
type Wrapped<type T> { public T value; }
enum Opt<type E> { None, Some(E) }
enum Other { Gone }
bool isBag<type T> = (Bag | Sack) in T;
bool nested<type T> = isCell<T := T>;
bool recursive<type T> = Box in T && recursive<T>;
bool packed<type T, type... Rest> = Box in T;
bool defaulted<type T, type U := T> = Box in U;
bool byIf<type T> = if (Box in T) true else false;
bool byMatch<type T> = match true { true => Box in T; else => false; };
bool byOther<type T> = !(Box in T);
void control<Show T>(T v) { v.show(); /* trait control */ }
void controlIntersection<Both T>(T v) { v.read(); /* read control */ }
void controlUnion<Either T>(T v) { v.show(); /* union control */ }
void controlClosed<Open<u8> T>(T v) { v.extract(); /* closed trait control */ }
void typeQuery<type T>(T v) { if Box in T { v.show(); /* own */ auto field = v.x; /* field */ } }
void typeEquality<type T>(T v) { if T == Box { v.show(); /* equality */ auto field = v.x; /* field equality */ } }
void generic<type T, type E>(T! v, E n) {
    if Bag in T { v.put(n); /* mutable */ T made = T:make(n); /* path */ }
    if ByteBag in T { v.put(n); /* type alias */ }
}
void typeVariant<type T>() { if Opt in T { T v = T:None; /* variant */ } }
void traitQuery<type T>(T v) { if Show in T { v.show(); /* trait */ } }
void unionQuery<type T>(T v) { if ((Show | Read) in T) { v.show(); /* union */ } }
void aliasUnion<type T>(T v) { if Either in T { v.show(); /* alias union */ } }
void orQuery<type T>(T v) { if (Show in T || Read in T) { v.show(); /* or */ } }
void intersectionQuery<type T>(T v) { if Both in T { v.read(); /* intersection */ } }
void directIntersection<type T>(T v) { if ((Show & Read) in T) { v.read(); /* direct intersection */ } }
void existing<Show T>(T v) { if Read in T { v.show(); /* existing */ v.read(); /* existing read */ } }
void ambiguous<Show T>(T v) { if Competing in T { v.show(); /* ambiguous */ } }
void layered<type T>(T v) { if Show in T { if Read in T { v.show(); /* layered show */ v.read(); /* layered read */ } } }
void own<type T>(T v) { if Show in T { if Box in T { v.show(); /* layered own */ } } }
void reverseOwn<type T>(T v) { if Box in T { if Show in T { v.show(); /* outer own */ } } }
void openTrait<type T>(T v) { if Open in T { v.extract(); /* open trait */ } }
void closedTrait<type T>(T v) { if Open<u8> in T { v.extract(); /* closed trait */ } }
void rightTrait<trait R>() { if Box in R { R:make(); /* right trait */ } }
void mixedOr<type T>(T v) { if (Box in T || Show in T) { v.show(); /* mixed or */ } }
void mixedUnion<type T>(T v) { if ((Box | Show) in T) { v.show(); /* mixed union */ } }
i32 declared<type T>(T v) if T == Box => v.x; /* function */
type Methods {
    public i32 declaration<type T>(~T v) if Box in T {
        auto callback = [v] i32() => v.x; /* lambda */
        return callback();
    }
}
type Conditional<type T> if Box in T { public i32 value(T v) => v.x; /* type body */ }
enum ConditionalEnum<type T> if Box in T { Item, public i32 value(T v) => v.x; /* enum body */ }
trait Read in Wrapped<type T> if Box in T { i32 read(self) { T v = {x = 1}; return v.x; /* implementation */ } }
i32 priority<type T>(T v) if Box in T { if T == Cup { return v.x; /* inner */ } return v.x; /* outer */ }
void constant<type T>(T! v, u8 n) if isBag<T> { v.put(n); /* constant */ }
void imported<type T>(T v) if isCell<T> { auto x = v.field; /* imported */ }
void expanded<type T>(T v) if nested<T> { auto x = v.field; /* nested */ }
void aliases<type T>(T v) {
    type M = T;
    if M == Box { auto x = v.x; /* alias to parameter */ }
    if Box in T { M m = {x = 1}; auto x = m.x; /* parameter to alias */ }
}
void otherAlias<type T>(T v) { type M = T; M m = v; auto x = m.x; /* other alias */ }
void unknown<type T>(T v, bool flag) {
    if !(Box in T) { auto x = v.x; /* negated query */ }
    if !isBag<T> { auto x = v.x; /* negated constant */ }
    if recursive<T> { auto x = v.x; /* recursion */ }
    if defaulted { auto x = v.x; /* implicit argument */ }
    if defaulted<T> { auto x = v.x; /* default argument */ }
    if packed<T, u8> { auto x = v.x; /* pack */ }
    if byIf<T> { auto x = v.x; /* constant if */ }
    if byMatch<T> { auto x = v.x; /* constant match */ }
    if byOther<T> { auto x = v.x; /* constant unary */ }
    if flag { auto x = v.x; /* runtime condition */ }
    if u8(u8) in T { auto x = v.x; /* function query */ }
    if Callable in T { auto x = v.x; /* aliased function query */ }
    if type(v) == Box { auto x = v.x; /* value comparison */ }
    if Show in v { v.show(); /* value query */ }
    if Bag in T { auto x = v.x.y; /* unknown argument */ }
}
"""
    path.write_text(source, encoding="utf8")
    program = {"name": "conditional members", "arguments": ["--no-std", path.name, library.name]}
    one = """\
void first(Box box, Bag<u8>! bag, CellType<i32> cell) {
    typeQuery(box); typeEquality(box); generic(bag!, 1u8); typeVariant<Opt<u8>>();
    traitQuery(box); unionQuery(box); aliasUnion(box); orQuery(box); intersectionQuery(box); directIntersection(box);
    existing(box); layered(box); own(box); reverseOwn(box); openTrait(box); controlClosed(box); closedTrait(box);
    declared(box); Methods:declaration(Box:make()); Conditional<Box>:value(box); ConditionalEnum<Box>:value(box);
    Read:read(Wrapped<Box> {value = Box:make()});
    priority(box); constant(bag!, 1u8); imported(cell); expanded(cell); aliases(box);
}
"""
    two = """\
void second(Cup cup, Bag<i32>! other, Sack<u8>! sack, CellType<u8> cell) {
    typeQuery(cup); typeEquality(cup); typeVariant<Opt<i32>>(); generic(other!, 1i32); traitQuery(cup); unionQuery(cup);
    aliasUnion(cup); orQuery(cup); layered(cup); own(cup); reverseOwn(cup);
    imported(cell); expanded(cell); aliases(cup); constant(sack!, 1u8); openTrait(cup); closedTrait(cup);
}
"""
    off = "void discarded(Other! v) { typeQuery(v); typeVariant<Other>(); traitQuery(v); generic(v!, 1u8); rightTrait<Show>(); }\n"
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        previous = {}
        for version, extra in enumerate(("", one, one + two, off, ""), 1):
            code = source + extra
            if version != 1:
                client.edit(path, version, code)
            issues = [d for d in client.diagnostics(path, version) if d["severity"] == 1
                      and not (d["code"] == "type.constant-arguments"
                               and d["range"] == span(code, code.index("defaulted {"), "defaulted"))]
            check(not issues, f"version {version}: {issues}")
            styles = {}
            tokens = token_map(client, path.as_uri(), code, styles)

            def member(label, name):
                return member_result(client, path, code, at_label(code, label, name), styles, tokens)

            comparisons = {
                "own": ("equality", "show"), "layered own": ("equality", "show"), "outer own": ("equality", "show"),
                "trait": ("trait control", "show"), "union": ("union control", "show"),
                "alias union": ("union control", "show"), "or": ("union control", "show"),
                "existing": ("trait control", "show"), "layered show": ("trait control", "show"),
                "intersection": ("read control", "read"), "direct intersection": ("read control", "read"), "existing read": ("read control", "read"),
                "layered read": ("read control", "read"), "field": ("field equality", "x"),
                "closed trait": ("closed trait control", "extract"),
            }
            for label in ("function", "lambda", "type body", "enum body", "implementation", "outer", "alias to parameter", "parameter to alias"):
                comparisons[label] = ("field equality", "x")
            for label, (control, name) in comparisons.items():
                actual, expected = member(label, name), member(control, name)
                check(actual[0] and actual == expected, f"{label} v{version}: {actual} != {expected}")
            for label, name, signature in (
                ("mutable", "put", "void Bag<E>:put(self!, E x)"),
                ("path", "make", "Bag<E> Bag<E>:make(E x)"),
                ("variant", "None", "(variant) Opt<E>:None"),
                ("open trait", "extract", "E Open<E>:extract(self)"),
                ("imported", "field", "(field) E CellType<E>:field"),
                ("nested", "field", "(field) E CellType<E>:field"),
                ("inner", "x", "(field) i32 Cup:x"),
            ):
                actual = member(label, name)
                check(actual[0] == [f"```aoo\n{signature}\n```"] and actual[1] and actual[2], f"{label} v{version}: {actual}")
                check(previous.setdefault(label, actual) == actual, f"{label} v{version}: {actual}")
            check("aooModification" in member("mutable", "put")[3], repr(member("mutable", "put")))
            aliased = member("type alias", "put")
            check(aliased[0] == ["```aoo\nvoid Bag<E>:put(self!, E x)\n```", "```aoo\nE = u8\nByteBag = Bag<u8>\n```"],
                  f"closed alias v{version}: {aliased}")
            check(aliased[1:] == member("mutable", "put")[1:], repr(aliased))
            for label, name in (
                ("mixed or", "show"), ("mixed union", "show"), ("ambiguous", "show"), ("other alias", "x"),
                ("negated query", "x"), ("negated constant", "x"), ("recursion", "x"), ("implicit argument", "x"),
                ("default argument", "x"), ("pack", "x"), ("constant if", "x"), ("constant match", "x"), ("constant unary", "x"),
                ("runtime condition", "x"), ("function query", "x"), ("aliased function query", "x"), ("right trait", "make"),
                ("value comparison", "x"), ("value query", "show"), ("unknown argument", "y"),
            ):
                actual = member(label, name)
                check(not actual[0] and not actual[1], f"{label} v{version}: {actual}")
            constant = member("constant", "put")
            if version in (1, 4, 5):
                check(constant[0] == ["```aoo\nvoid Bag<E>:put(self!, E x) if (Bag in T)\n"
                                      "void Sack<E>:put(self!, E x) if (Sack in T)\n```"], repr(constant))
                check(len(locations(constant[1])) == 2, repr(constant))
            elif version == 2:
                check(constant[1] == member("mutable", "put")[1], repr(constant))
            else:
                check(constant[0] == ["```aoo\nvoid Bag<E>:put(self!, E x) if (T = Bag<u8>)\n"
                                      "void Sack<E>:put(self!, E x) if (T = Sack<u8>)\n```"], repr(constant))
                check(len(locations(constant[1])) == 2, repr(constant))
    print("open types, conditional traits and declarations, written aliases and expanded constants across five versions")


def condition_patterns(compiler: Path, root: Path) -> None:
    library = root / "variants.aoo"
    lib = """\
module variants;
export enum Opt<type E> { None, Some(E), Other(E) }
export enum Alt { None, Different }
export enum Result<type E> { Ok(u8), else: Failure(E), Missing }
export u8 None() => 0;
"""
    library.write_text(lib, encoding="utf8")
    path = root / "patterns.aoo"
    source = """\
import variants:{Alt, Opt, Result, None};
type Shape { public Opt<u8> option; public u8 number; }
type Another { public Opt<u16> option; }
trait Paint { void paint(self); }
type Color { trait Paint { void paint(self) {} } }
type Field { public Color color; }
type MoreFields { public Color color; public u8 number; }
type PlainField { public u8 number; }
void patterns<type T>(T v) {
    if Opt in T {
        match v {
            None /* none */ {}
            Some(n) /* some */ | Other(n) /* other */ {}
        };
    }
}
void fields<type T>(T v) {
    type Member = T:type:fields[0]:Type;
    if Opt in Member { Member value = Member:None; /* reflection alias */ }
    for auto member in T:type:fields {
        if Opt in member:Type {
            match v.(member) { None /* reflected none */ {} Some(n) /* reflected some */ {} Other(n) {} };
        }
    }
}
void otherFields<type T>(T v) {
    for auto member in T:type:fields {
        match v.(member) { None /* unrelated */ {} else {} };
    }
}
void boundedFields<type T>(T v) {
    type Member = T:type:fields[0]:Type;
    if Paint in Member { Member color = {}; color.paint(); /* alias trait */ }
    for auto member in T:type:fields {
        if Paint in member:Type { v.(member).paint(); /* reflected trait */ }
    }
}
void recover<type T>(~T v) {
    if Result in T {
        u8 item = v else match { Failure(n) /* failure */ => n as u8; Missing /* missing */ => 0; };
    }
}
void alternatives<type T>(T v) {
    if ((Opt | Alt) in T) { match v { None /* alternatives */ {} else {} }; }
}
"""
    path.write_text(source, encoding="utf8")
    program = {"name": "conditional patterns", "arguments": ["--no-std", path.name, library.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(library, lib)
        check(not client.diagnostics(library), "unexpected library diagnostics")
        none = lib.index("None")
        refs = client.request("textDocument/references", textDocument={"uri": library.as_uri()}, position=point(lib, none),
                              context={"includeDeclaration": False})
        for label in ("none", "reflected none", "alternatives"):
            check({"uri": path.as_uri(), "range": span(source, at_label(source, label, "None"), "None")} in refs, repr(refs))
        check({"uri": path.as_uri(), "range": span(source, at_label(source, "unrelated", "None"), "None")} not in refs, repr(refs))
        client.open(path, source)
        one = ("void first(Opt<u8> a, Shape b, ~Result<u8> c, Field field) "
               "{ patterns(a); fields(b); recover(~c); alternatives(a); boundedFields(field); }\n")
        two = one + ("void second(Opt<u16> a, Another b, ~Result<u16> c, MoreFields field) "
                     "{ patterns(a); fields(b); recover(~c); alternatives(Alt:None); boundedFields(field); }\n")
        off = "void discarded(u8 a, ~i32 b, PlainField field) { patterns(a); recover(~b); alternatives(a); boundedFields(field); }\n"
        for version, extra in enumerate(("", one, two, off, ""), 1):
            code = source + extra
            if version != 1:
                client.edit(path, version, code)
            issues = [d for d in client.diagnostics(path, version) if d["severity"] == 1]
            check(not issues, f"version {version}: {issues}")
            tokens = token_map(client, path.as_uri(), code)
            for label, name, signature, declaration in (
                ("none", "None", "Opt<E>:None", "{ None"),
                ("some", "Some", "Opt<E>:Some(E)", "None, Some"),
                ("other", "Other", "Opt<E>:Other(E)", "Some(E), Other"),
                ("reflection alias", "None", "Opt<E>:None", "{ None"),
                ("reflected none", "None", "Opt<E>:None", "{ None"),
                ("reflected some", "Some", "Opt<E>:Some(E)", "None, Some"),
                ("failure", "Failure", "Result<E>:Failure(E)", "else: Failure"),
                ("missing", "Missing", "Result<E>:Missing", "Failure(E), Missing"),
            ):
                offset = at_label(code, label, name)
                pos = point(code, offset)
                answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=pos)
                check(answer and hover_text(answer) == f"```aoo\n(variant) {signature}\n```", f"{label}: {answer}")
                check(tokens.get((pos["line"], pos["character"])) == Token(name, "enumMember", False), f"{label}: {pos}")
                expected = location(library, lib, declaration, name)
                check(definition(client, path.as_uri(), code, offset) == expected, f"{label}: {expected}")
            target = at_label(code, "alternatives", "None")
            expected = [location(library, lib, "Opt<type E> { None", "None")]
            if version != 2:
                expected.append(location(library, lib, "enum Alt { None", "None"))
            actual = locations(definition(client, path.as_uri(), code, target))
            check(actual == expected, f"alternatives v{version}: {actual} != {expected}")
            if version in (1, 4, 5):
                exact(client, path, code, "None /* alternatives */", "None",
                      "(variant) Opt<E>:None if (Opt in T)\n(variant) Alt:None if (Alt in T)")
            expected_trait = location(path, code, "trait Paint { void paint", "paint")
            for label, snippet in (("alias trait", "color.paint();"), ("reflected trait", "v.(member).paint();")):
                exact(client, path, code, snippet, "paint", "void Paint:paint(self)")
                target = at_label(code, label, "paint")
                check(definition(client, path.as_uri(), code, target) == expected_trait, label)
    print("conditional match and else-match variants, reflection fields and references from an unopened file")


def condition_disagreement(compiler: Path, root: Path) -> None:
    path = root / "disagreement.aoo"
    code = DECLARATIONS + """\
void full<type T>(T v) { if (Box in T || Cup in T) { v.show(); /* full */ } }
void partial<type T>(T v) { if ((Box | Counter) in T) { v.show(); /* partial */ } }
void missing<type T>(T v) { if ((Box | Cup) in T) { v.absent(); /* missing */ } }
"""
    path.write_text(code, encoding="utf8")
    program = {"name": "conditional candidates", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, code)
        targets = [location(path, code, snippet, "show") for snippet in ("public void show", "trait Show in Cup { void show")]
        uri = path.as_uri()
        one = "void first(Box v) { full(v); partial(v); missing(1u8); }\n"
        two = one + "void second(Cup v) { full(v); partial(2u8); missing(2i32); }\n"
        off = "void discarded(u8 v) { full(v); partial(v); missing(v); }\n"
        for version, extra in enumerate(("", one, two, off, ""), 1):
            text = code + extra
            if version != 1:
                client.edit(path, version, text)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            if version in (1, 4, 5):
                exact(client, path, text, "v.show(); /* full */", "show",
                      "void Box:show(self) if (Box in T)\nvoid Cup:show(self) if (Cup in T)")
                exact(client, path, text, "v.show(); /* partial */", "show", "void Box:show(self) if (Box in T)")
            elif version == 2:
                exact(client, path, text, "v.show(); /* full */", "show", "void Box:show(self) if (T = Box)")
            else:
                exact(client, path, text, "v.show(); /* full */", "show",
                      "void Box:show(self) if (T = Box)\nvoid Cup:show(self) if (T = Cup)")
            for label, expected in (("full", targets[:1] if version == 2 else targets), ("partial", targets[:1])):
                start = at_label(text, label, "show")
                for at in (start, start + len("show")):
                    found = locations(definition(client, uri, text, at))
                    check(found == expected, f"{label}: {found} != {expected}")
                refs = client.request("textDocument/references", textDocument={"uri": uri}, position=point(text, start),
                                      context={"includeDeclaration": True})
                check(all(target in refs for target in expected), repr(refs))
                highlights = client.request("textDocument/documentHighlight", textDocument={"uri": uri}, position=point(text, start))
                check(all(any(item["range"] == target["range"] for item in highlights) for target in expected), repr(highlights))
            at = at_label(text, "missing", "absent")
            check(not definition(client, uri, text, at) and not client.request(
                "textDocument/hover", textDocument={"uri": uri}, position=point(text, at)), "a missing candidate returned a member")
    print("all, some and none of the written candidates provide the member")


def standard_condition_members(compiler: Path, root: Path) -> None:
    path = ROOT / "std/json/conversion.aoo"
    code = path.read_text("utf8")
    values = ("values.aoo",)
    array = ("container/array.aoo",)
    maps = ("container/map.aoo", "container/hash_map.aoo", "container/sorted_map.aoo")
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        check(not client.diagnostics(path), "unexpected JSON conversion diagnostics")
        styles = {}
        tokens = token_map(client, path.as_uri(), code, styles)
        for line, name, kind, files, modified in (
            (91, "None", "enumMember", values, False), (97, "Some", "enumMember", values, False),
            (197, "new", "method", array, False), (198, "reserve", "method", array, True),
            (202, "push", "method", array, True), (214, "new", "method", maps, False),
            (218, "insert", "method", maps, True), (246, "new", "method", maps, False),
            (251, "insert", "method", maps, True), (298, "None", "enumMember", values, False),
            (444, "Some", "enumMember", values, False), (445, "None", "enumMember", values, False),
            (456, "len", "method", maps, False), (488, "None", "enumMember", values, False),
            (489, "Some", "enumMember", values, False),
        ):
            lines = code.splitlines(keepends=True)
            offset = sum(map(len, lines[:line - 1])) + lines[line - 1].index(name)
            answer, target, token, modifiers = member_result(client, path, code, offset, styles, tokens)
            expected = {(ROOT / "std" / file).as_uri() for file in files}
            check({place["uri"] for place in locations(target)} == expected, f"{line}:{name}: {target}")
            check(answer and token == Token(name, kind, False) and ("aooModification" in modifiers) == modified,
                  f"{line}:{name}: {(answer, token, modifiers)}")
    print("all 15 conditional member sites in std/json/conversion.aoo")