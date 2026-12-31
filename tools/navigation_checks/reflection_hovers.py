from __future__ import annotations

from pathlib import Path
import re

from lsp_checks.client import Client, server
from test_frontend import ROOT, check

from .support import MARKDOWN, exact, point, span


SIZE = "The size in bytes, including padding."
COUNT = "The number of elements in the pack."
FIELDS = "Every field of the type, including private ones, in declaration order."
NAME = "The name of the field."


def reflection_declarations(compiler: Path, root: Path) -> None:
    source = """\
module hover_reflection;
type Point { public u8 x = 3; public u16 y; }
enum Shape as u8 { Empty, Circle(f64) = 4 }
type Holder<type T, usize N> {}
type Many<type... Ts> {}
trait Draw {}
trait Template<type T> {}
type Callback = [u64!]u8*(~Point, u8!);
type Pipeline = u8~>u16;
type Fixed = u16[3];
usize size = Point:type:size;
usize alignment = Point:type:align;
usize index = Point:y:index;
usize offset = Point:y:offset;
usize count = Fixed:type:len;
bool enumeration = Shape:type:is_enum;
bool defaulted = Point:x:has_default;
auto name = Point:type:name;
auto moduleName = Point:type:module;
type Element = Fixed:type:ElementType;
type Returns = Callback:type:ReturnType;
type Yields = Pipeline:type:YieldType;
type Tag = Shape:enum:TagType;
type Payload = Shape:Circle:PayloadType;
trait Pointee = Draw*:type:ElementTrait;
u8 tag = Shape:Circle:tag;
u8 discriminant(Shape shape) => Shape:enum:tag_of(shape);
auto initial = Point:x:default_value;
auto argumentValue = Holder<u8, 3>:type:args[1]:value;
usize indexOfParam = Holder<u8, 3>:type:args[0]:parameter_index;
usize fields = Point:type:fields:len;
usize variants = Shape:enum:variants:len;
usize parameters = Callback:type:params:len;
usize captures = Callback:type:captures:len;
usize arguments = Holder<u8, 3>:type:args:len;
usize empty = Point:type:args:len;
usize traitArgs = Template<u8>:trait:args:len;
type ManyElement = Many<u8, u16>:type:args[1]:Type;
usize wide = Many<u8, u16, u32, u64, i8, i16, i32, i64, bool, f32>:type:args:len;
void handles(Point point) {
    u8 field = point.(Point:x);
    auto variant = (Shape:enum:variants[1])(1f64);
    type Param = Callback:type:params[0]:Type;
    type Capture = Callback:type:captures[0]:Type;
}
"""
    path = root / "reflection-declarations.aoo"
    path.write_text(source, encoding="utf8")
    program = {"name": "reflection declarations", "arguments": ["--no-std", path.name]}
    cases = (
        ("Point:type:size", "size", "usize Point:type:size\nPoint:type:size = 4", SIZE),
        ("Point:type:align", "align", "usize Point:type:align\nPoint:type:align = 2", "The alignment in bytes."),
        ("Point:y:index", "index", "usize Point:y:index\nPoint:y:index = 1", "The position of the field in declaration order, counting each field-pack element."),
        ("Point:y:offset", "offset", "usize Point:y:offset\nPoint:y:offset = 2", "The distance in bytes from the start of the value to the field."),
        ("Fixed:type:len", "len", "usize Fixed:type:len\nFixed:type:len = 3", "The number of elements."),
        ("Shape:type:is_enum", "is_enum", "bool Shape:type:is_enum\nShape:type:is_enum = true", "Whether the type is an enum type."),
        ("Point:x:has_default", "has_default", "bool Point:x:has_default\nPoint:x:has_default = true", "Whether a value construction may omit this field."),
        ("Point:type:name", "name", 'u8[auto] Point:type:name\nPoint:type:name = "Point"',
         "The name of the type, without its module path, its comptime arguments or its type attributes."),
        ("Point:type:module", "module", 'u8[auto] Point:type:module\nPoint:type:module = "hover_reflection"',
         'The full path of the module that declares the type, such as `"std:container"`.'),
        ("Callback:type:ReturnType", "ReturnType", "type Callback:type:ReturnType\nCallback:type:ReturnType = u8*", "The return type, with its type attributes."),
        ("Pipeline:type:YieldType", "YieldType", "type Pipeline:type:YieldType\nPipeline:type:YieldType = u8", "The yield type, with its type attributes."),
        ("Shape:enum:TagType", "TagType", "type Shape:enum:TagType\nShape:enum:TagType = u8", "The tag type, which is `void` for an enum without a tag."),
        ("Shape:Circle:PayloadType", "PayloadType", "type Shape:Circle:PayloadType\nShape:Circle:PayloadType = f64", "The payload type of the variant, or void if it has no payload."),
        ("Draw*:type:ElementTrait", "ElementTrait", "trait Draw*:type:ElementTrait\nDraw*:type:ElementTrait = Draw", "The trait that the pointer points to, so `Draw!*?:type:ElementTrait` is `Draw`."),
        ("Shape:Circle:tag", "tag", "u8 Shape:Circle:tag\nShape:Circle:tag = 4", "The discriminant value of the variant."),
        ("Shape:enum:tag_of", "tag_of", "u8 Shape:enum:tag_of(Shape value)", "Returns the discriminant value of the active variant of the argument."),
        ("Point:x:default_value", "default_value", "u8 Point:x:default_value\nPoint:x:default_value = 3", "Creates a new value from the field's declared default."),
        ("Holder<u8, 3>:type:args[1]:value", "value", "usize Holder<u8, 3>:type:args[1]:value\nHolder<u8, 3>:type:args[1]:value = 3", "The value that was passed, of the parameter's type."),
        ("Holder<u8, 3>:type:args[0]:parameter_index", "parameter_index", "usize Holder<u8, 3>:type:args[0]:parameter_index\nHolder<u8, 3>:type:args[0]:parameter_index = 0", "The position of the parameter that received the argument, starting from 0."),
        ("Point:type:fields:len", "len", "usize Point:type:fields:len\nPoint:type:fields:len = 2", COUNT),
        ("Point:type:fields", "fields", "Point:type:fields = (pack Point:x, Point:y)", FIELDS),
        ("Shape:enum:variants", "variants", "Shape:enum:variants = (pack Shape:Empty, Shape:Circle)", "Every variant of the enum, in declaration order."),
        ("Callback:type:params", "params", "Callback:type:params = (pack ~Point, u8!)", "The parameters of the signature in order."),
        ("Callback:type:captures", "captures", "Callback:type:captures = (pack u64!)", "The captures in the order of the capture list."),
        ("Holder<u8, 3>:type:args", "args", "Holder<u8, 3>:type:args = (pack u8, 3)", "The comptime arguments of the type in order."),
        ("Point:type:args", "args", "Point:type:args = (pack)", "The comptime arguments of the type in order."),
        ("Template<u8>:trait:args", "args", "Template<u8>:trait:args = (pack u8)", "The comptime arguments of the trait in order, like the `args` of a type."),
        ("point.(Point:x)", "x", "(field) u8 Point:x", ""),
        ("Shape:enum:variants[1]", "[1]", "(variant) Shape:Circle(f64)", ""),
        ("Callback:type:params[0]", "[0]", "(parameter) ~Point", ""),
        ("Callback:type:captures[0]", "[0]", "(capture) u64!", ""),
        ("Holder<u8, 3>:type:args[1]:value", "[1]", "(comptime) usize N\nN = 3", ""),
        ("Holder<u8, 3>:type:args[0]:parameter_index", "[0]", "type T\nT = u8", ""),
        ("Many<u8, u16>:type:args[1]", "[1]", "type... Ts\nTs[1] = u16", ""),
        ("Many<u8, u16, u32, u64, i8, i16, i32, i64, bool, f32>:type:args", "args",
         "Many<u8, u16, u32, u64, i8, i16, i32, i64, bool, f32>:type:args = (pack u8, u16, u32, u64, i8, i16, i32, i64, ... 2 more)",
         "The comptime arguments of the type in order."),
    )
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        diagnostics = client.diagnostics(path)
        check(not diagnostics, repr(diagnostics))
        for snippet, word, signature, docs in cases:
            exact(client, path, source, snippet, word, signature, docs)
        exact(client, path, source, "Fixed:type:ElementType", "ElementType", "type Fixed:type:ElementType\nFixed:type:ElementType = u16",
              "The element type of an array or a slice, the pointee type of a pointer, or the type of the bounds of a range type, with its type attributes, so `u8![]:type:ElementType` is `u8!`, and for `type Digits = u8..=u8;`, `Digits:type:ElementType` is `u8`.")
        for snippet, word in (("Point:type:size", "type"), ("Shape:enum:tag_of", "enum"), ("Template<u8>:trait:args", "trait")):
            at = source.index(snippet) + snippet.index(word)
            answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(source, at))
            check(answer is None, f"reflection namespace {word} gained a hover: {answer}")
    print("known reflection declarations, values, packs and handles")


def reflection_instances(compiler: Path, root: Path) -> None:
    source = """\
type A { public u8 x; }
type B { public u16 y; public u32 z; }
type Box<type Item> {}
usize argumentCount<type T>() => T:type:args:len;
usize inspect<type T>(T value) if T:type:fields:len > 0 {
    auto size = T:type:size;
    auto name = T:type:fields[0]:name;
    for auto f in T:type:fields { auto selected = value.(f); }
    return size;
}
bool publicFields<type T> = ...&&'f(T:type:fields'f:is_public);
void dependent<type T, enum E>(E value) {
    auto tag = E:enum:variants[0]:tag;
    auto active = E:enum:tag_of(value);
    auto a = T:type:args[0]:value;
    for auto f in T:type:fields { auto defaulted = f:default_value; }
}
"""
    calls = "void calls(A a, B b) { inspect(a); inspect(b); argumentCount<A>(); argumentCount<Box<B>>(); }\n"
    path = root / "reflection-instances.aoo"
    path.write_text(source, encoding="utf8")
    program = {"name": "reflection instances", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, suffix in enumerate(("", calls, ""), 1):
            code = source + suffix
            if version != 1:
                client.edit(path, version, code)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            for snippet, word, signature, rows, docs in (
                ("T:type:size", "size", "usize T:type:size", '\nT:type:size = 1 if (T = A)\nT:type:size = 8 if (T = B)', SIZE),
                ("T:type:fields:len", "len", "usize T:type:fields:len", '\nT:type:fields:len = 1 if (T = A)\nT:type:fields:len = 2 if (T = B)', COUNT),
                ("T:type:args:len", "len", "usize T:type:args:len", '\nT:type:args:len = 0 if (T = A)\nT:type:args:len = 1 if (T = Box<B>)', COUNT),
                ("auto f in T:type:fields", "fields", "auto... T:type:fields", '\nT:type:fields = (pack A:x) if (T = A)\nT:type:fields = (pack B:y, B:z) if (T = B)', FIELDS),
                ("T:type:fields[0]:name", "name", "u8[auto] T:type:fields[0]:name", '\nT:type:fields[0]:name = "x" if (T = A)\nT:type:fields[0]:name = "y" if (T = B)', NAME),
            ):
                exact(client, path, code, snippet, word, signature + (rows if suffix else ""), docs)
            exact(client, path, code, "value.(f)", "f", "auto f in T:type:fields", within=len("value.("))
            exact(client, path, code, "T:type:fields[0]:name", "[0]", "auto T:type:fields[0]")
            exact(client, path, code, "T:type:fields'f:is_public", "fields", "auto T:type:fields'f")
            exact(client, path, code, "E:enum:variants[0]:tag", "tag", "E:enum:TagType E:enum:variants[0]:tag", "The discriminant value of the variant.")
            exact(client, path, code, "E:enum:tag_of", "tag_of", "E:enum:TagType E:enum:tag_of(E value)", "Returns the discriminant value of the active variant of the argument.")
            exact(client, path, code, "T:type:args[0]:value", "value", "auto T:type:args[0]:value", "The value that was passed, of the parameter's type.")
            exact(client, path, code, "f:default_value", "default_value", "f:Type f:default_value", "Creates a new value from the field's declared default.")
    print("symbolic, observed and removed reflection instances")


def reflection_pack_lengths(compiler: Path, root: Path) -> None:
    source = """\
type Tuple<type... Ts> [public Ts... items;]
usize count<type... Ts>(Ts... args) if Ts:len >= 0 { return args:len; }
usize members<type... Ts>(Tuple<...Ts> value) => value.items:len;
"""
    calls = "usize uses(Tuple<u8, u16> pair) => count(1u8) + count(1u8, 2u16) + members(pair);\n"
    path = root / "reflection-pack-lengths.aoo"
    path.write_text(source, encoding="utf8")
    program = {"name": "reflection pack lengths", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, suffix in enumerate(("", calls, ""), 1):
            code = source + suffix
            if version != 1:
                client.edit(path, version, code)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            for snippet in ("Ts:len", "args:len", "value.items:len"):
                expected = f"usize {snippet}"
                if suffix:
                    if snippet == "value.items:len":
                        expected += "\nvalue.items:len = 2 if (Ts = (pack u8, u16))"
                    else:
                        expected += f"\n{snippet} = 1 if (Ts = (pack u8))\n{snippet} = 2 if (Ts = (pack u8, u16))"
                exact(client, path, code, snippet, "len", expected, COUNT)
    print("type, runtime and field pack lengths across edits")


def reflection_type_results(compiler: Path, root: Path) -> None:
    source = """\
enum Small as u8 { Empty = 3, Data(u8) }
enum Large as u16 { Empty = 5, Data(u16) }
usize enumItems<enum E>(E value) {
    type Tag = E:enum:TagType;
    type Payload = E:enum:variants[1]:PayloadType;
    auto tag = E:enum:variants[0]:tag;
    auto active = E:enum:tag_of(value);
    return E:enum:variants:len;
}
type CallbackA = [u8!]u16(~u8);
type CallbackB = [u16]u32(u16!);
void signature<type C>() {
    type Result = C:type:ReturnType;
    type Parameter = C:type:params[0]:Type;
    type Capture = C:type:captures[0]:Type;
}
type Box<type S, usize N> {}
void arguments<type T>() {
    type First = T:type:args[0]:Type;
    usize second = T:type:args[1]:value;
}
trait Draw {}
trait Paint {}
bool element<type P>() => P:type:ElementTrait:trait:is_named;
"""
    calls = """\
void observe(Small s, Large l) {
    enumItems(s); enumItems(l);
    signature<CallbackA>(); signature<CallbackB>();
    arguments<Box<u8, 3>>(); arguments<Box<u16, 5>>();
    element<Draw*>(); element<Paint*>();
}
"""
    path = root / "reflection-type-results.aoo"
    path.write_text(source, encoding="utf8")
    program = {"name": "reflection type results", "arguments": ["--no-std", path.name]}
    cases = (
        ("E:enum:TagType", "TagType", "type", "type", "E", (("Large", "u16"), ("Small", "u8")),
         "The tag type, which is `void` for an enum without a tag."),
        ("E:enum:variants[1]:PayloadType", "PayloadType", "type", "type", "E", (("Large", "u16"), ("Small", "u8")),
         "The payload type of the variant, or void if it has no payload."),
        ("E:enum:variants[0]:tag", "tag", "E:enum:TagType", "E:enum:TagType", "E", (("Large", "5"), ("Small", "3")),
         "The discriminant value of the variant."),
        ("E:enum:variants", "variants", "auto...", "auto...", "E",
         (("Large", "(pack Large:Empty, Large:Data)"), ("Small", "(pack Small:Empty, Small:Data)")), "Every variant of the enum, in declaration order."),
        ("C:type:ReturnType", "ReturnType", "type", "type", "C", (("[u16]u32(u16!)", "u32"), ("[u8!]u16(~u8)", "u16")),
         "The return type, with its type attributes."),
        ("C:type:params", "params", "auto...", "auto...", "C", (("[u16]u32(u16!)", "(pack u16!)"), ("[u8!]u16(~u8)", "(pack ~u8)")),
         "The parameters of the signature in order."),
        ("C:type:captures", "captures", "auto...", "auto...", "C", (("[u16]u32(u16!)", "(pack u16)"), ("[u8!]u16(~u8)", "(pack u8!)")),
         "The captures in the order of the capture list."),
        ("T:type:args[0]:Type", "Type", "type", "type", "T", (("Box<u16, 5usize>", "u16"), ("Box<u8, 3usize>", "u8")),
         "The type that was passed."),
        ("T:type:args[1]:value", "value", "auto", "auto", "T", (("Box<u16, 5usize>", "5"), ("Box<u8, 3usize>", "3")),
         "The value that was passed, of the parameter's type."),
        ("P:type:ElementTrait", "ElementTrait", "trait", "trait", "P", (("Draw*", "Draw"), ("Paint*", "Paint")),
         "The trait that the pointer points to, so `Draw!*?:type:ElementTrait` is `Draw`."),
    )
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, suffix in enumerate(("", calls), 1):
            code = source + suffix
            if version == 2:
                client.edit(path, version, code)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            for snippet, word, unknown, instantiated, name, rows, docs in cases:
                expected = (instantiated if suffix else unknown) + " " + snippet
                if suffix:
                    for subject, value in rows:
                        expected += f"\n{snippet} = {value} if ({name} = {subject})"
                exact(client, path, code, snippet, word, expected, docs, within=snippet.rindex(word))
    print("dependent type, trait, enum, callable and argument results")


def standard_reflection_lengths(compiler: Path, root: Path) -> None:
    count = 0
    for filename, pattern in (
        ("io/byte_sink.aoo", r"if Pieces:len == 0 \|\| Pieces:len == Ts:len \+ 1"),
        ("io/print.aoo", r"piecesLenValid<Pieces:len, Ts:len>"),
        ("text/string.aoo", r"if Pieces:len == 0 \|\| Pieces:len == Ts:len \+ 1"),
        ("json/conversion.aoo", r"T:type:fields:len"),
    ):
        path = ROOT / "std" / filename
        source = path.read_text("utf8")
        regions = list(re.finditer(pattern, source))
        check(regions, f"std/{filename}: no pack length expression matching {pattern!r}")
        with server(compiler, root, capabilities=MARKDOWN) as client:
            client.open(path, source)
            check(not client.diagnostics(path), filename)
            for region in regions:
                for item in re.finditer(r"(?:T:type:fields|Pieces|Ts):len", region[0]):
                    at = region.start() + item.start() + len(item[0]) - 3
                    answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(source, at))
                    check(answer and answer["range"] == span(source, at, "len") and len(answer["contents"]) == 2,
                          f"{filename} at {point(source, at)}: {answer}")
                    block, docs = answer["contents"]
                    fence, signature, *details, end = block.splitlines()
                    check(fence == "```aoo" and signature == f"usize {item[0]}" and end == "```" and docs == COUNT, repr(answer))
                    row = rf"{re.escape(item[0])} = \d+(?: if \(.+\))?|\.\.\. and \d+ more"
                    check(all(re.fullmatch(row, line) for line in details), repr(answer))
                    count += 1
    print(f"{count} standard library pack length hovers")

def reflection_conditions(compiler: Path, root: Path) -> None:
    source = """\
type P { public u8 x; public u16 y; }
type Q { public u32 x; }
type R { public u8 z; }
type Holder<type T> { public T item; }
type Box<type T, usize N> { public usize value = N; }
trait Draw {}
trait Paint {}
enum E1 as u8 { A = 1, B(i32) }
enum E2 as u8 { A = 1, B(u8) }
enum E3 as u16 { A = 3, B(u8) }
type C1 = [u8]u8(u8);
type C2 = [u8]u16(u8);
type C3 = [u8]u16(u16);
void inspect<type T>(T value) {
    auto size = T:type:size;
    auto name = T:type:name;
    auto indirect = Holder<T>:type:size;
    auto declared = type(value):type:size;
    auto fixed = P:type:size;
    for auto f in T:type:fields { auto each = f:name; }
}
void byAlias<type T>() {
    type E = T:type:ElementType;
    auto indirect = E:type:size;
}
void byTrait<type T>() { type Item = T:type:ElementTrait; }
void byPack<type T>() { for auto p in T:type:params {} }
void byValue<type T>() {
    auto argument = T:type:args[1]:value;
    auto initial = T:type:fields[0]:default_value;
}
void byEnum<enum E>(E value) {
    auto tag = E:enum:variants[0]:tag;
    auto active = E:enum:tag_of(value);
}
void guarded<type T, bool Take>() { if Take { auto conditional = T:type:size; } }
type Outer<type T> {
    public usize size(self) => T:type:size;
}
usize plain() => P:type:size;
"""
    first = """\
void first(P p, E1 e, Outer<P> a) {
    inspect(p); byAlias<u8[4]>(); byTrait<Draw*>(); byPack<C1>(); byValue<Box<u8, 2>>(); byEnum(e); a.size();
    guarded<P, true>();
}
"""
    equal = """\
void equal(Q q, E2 e, Outer<Q> a) {
    inspect(q); byAlias<u8[8]>(); byTrait<Draw!*>(); byPack<C2>(); byValue<Box<u16, 2>>(); byEnum(e); a.size();
    guarded<P, false>();
}
"""
    different = """\
void different(R r, E3 e, Outer<R> a) {
    inspect(r); byAlias<u16[4]>(); byTrait<Paint*>(); byPack<C3>(); byValue<Box<u16, 5>>(); byEnum(e); a.size();
    guarded<Q, false>();
}
"""
    cases = (
        ("auto size = T:type:size", "T:type:size", "usize", SIZE, "T", ("P", "4"), ("Q", "4"), ("R", "1")),
        ("T:type:name", "T:type:name", "u8[auto]",
         "The name of the type, without its module path, its comptime arguments or its type attributes.", "T",
         ("P", '"P"'), ("Q", '"Q"'), ("R", '"R"')),
        ("Holder<T>:type:size", "Holder<T>:type:size", "usize", SIZE, "T", ("P", "4"), ("Q", "4"), ("R", "1")),
        ("type(value):type:size", "type(value):type:size", "usize", SIZE, "T", ("P", "4"), ("Q", "4"), ("R", "1")),
        ("T:type:fields {", "T:type:fields", "auto...", FIELDS, "T",
         ("P", "(pack P:x, P:y)"), ("Q", "(pack Q:x)"), ("R", "(pack R:z)")),
        ("f:name", "f:name", "u8[auto]", NAME, "T", None, ("Q", '"x"'), ("R", '"z"')),
        ("T:type:ElementType", "T:type:ElementType", "type",
         "The element type of an array or a slice, the pointee type of a pointer, or the type of the bounds of a range type, "
         "with its type attributes, so `u8![]:type:ElementType` is `u8!`, and for `type Digits = u8..=u8;`, "
         "`Digits:type:ElementType` is `u8`.", "T",
         ("u8[4]", "u8"), ("u8[8]", "u8"), ("u16[4]", "u16")),
        ("E:type:size", "E:type:size", "usize", SIZE, "T", ("u8[4]", "1"), ("u8[8]", "1"), ("u16[4]", "2")),
        ("T:type:ElementTrait", "T:type:ElementTrait", "trait",
         "The trait that the pointer points to, so `Draw!*?:type:ElementTrait` is `Draw`.", "T",
         ("Draw*", "Draw"), ("Draw!*", "Draw"), ("Paint*", "Paint")),
        ("T:type:params", "T:type:params", "auto...", "The parameters of the signature in order.", "T",
         ("[u8]u8(u8)", "(pack u8)"), ("[u8]u16(u8)", "(pack u8)"), ("[u8]u16(u16)", "(pack u16)")),
        ("T:type:args[1]:value", "T:type:args[1]:value", "auto", "The value that was passed, of the parameter's type.", "T",
         ("Box<u8, 2usize>", "2"), ("Box<u16, 2usize>", "2"), ("Box<u16, 5usize>", "5")),
        ("T:type:fields[0]:default_value", "T:type:fields[0]:default_value", "T:type:fields[0]:Type",
         "Creates a new value from the field's declared default.", "T",
         ("Box<u8, 2usize>", "2"), ("Box<u16, 2usize>", "2"), ("Box<u16, 5usize>", "5")),
        ("E:enum:variants[0]:tag", "E:enum:variants[0]:tag", "E:enum:TagType",
         "The discriminant value of the variant.", "E", ("E1", "1"), ("E2", "1"), ("E3", "3")),
        ("size(self) => T:type:size", "T:type:size", "usize", SIZE, "T", ("P", "4"), ("Q", "4"), ("R", "1")),
    )
    path = root / "reflection-conditions.aoo"
    path.write_text(source, encoding="utf8")
    program = {"name": "reflection conditions", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program], capabilities=MARKDOWN) as client:
        client.open(path, source)
        for version, (suffix, instances) in enumerate((("", ()), (first, (0,)), (first + equal, (0, 1)),
                                                        (first + different, (0, 2)), ("", ())), 1):
            code = source + suffix
            if version > 1:
                client.edit(path, version, code)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            for snippet, written, kind, docs, parameter, *results in cases:
                word = written.rsplit(":", 1)[1]
                expected = kind + " " + written
                for case, value in sorted(results[i] for i in instances if results[i] is not None):
                    expected += f"\n{written} = {value} if ({parameter} = {case})"
                exact(client, path, code, snippet, word, expected, docs, within=snippet.rindex(word))
            exact(client, path, code, "E:enum:tag_of", "tag_of", "E:enum:TagType E:enum:tag_of(E value)",
                  "Returns the discriminant value of the active variant of the argument.")
            conditional = "usize T:type:size"
            if instances:
                conditional += "\nT:type:size = 4 if (T = P, Take = true)"
            exact(client, path, code, "conditional = T:type:size", "size", conditional, SIZE)
            for snippet in ("fixed = P:type:size", "plain() => P:type:size"):
                expected = "usize P:type:size"
                if instances or snippet.startswith("plain"):
                    expected += "\nP:type:size = 4"
                exact(client, path, code, snippet, "size", expected, SIZE, within=snippet.rindex("size"))