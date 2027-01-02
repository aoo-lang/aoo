from __future__ import annotations

from pathlib import Path
from typing import cast

from test_frontend import ROOT, check
from lsp_checks.client import Client, Message, server

from .support import point, span, token_map, definition, hover


def hints(client: Client, path: Path, code: str, requested: Message | None = None) -> list[Message]:
    answer = client.request("textDocument/inlayHint", textDocument={"uri": path.as_uri()},
                            range=requested or span(code, 0, code))
    assert isinstance(answer, list), answer
    for item in answer:
        expression = item.pop("data")["expression"]
        check(item["position"] in (expression["start"], expression["end"]), repr((item, expression)))
    return cast(list[Message], answer)


def marked_hints(marked: str) -> tuple[str, list[Message]]:
    """Put each expected label between {| and |} in its insertion position."""
    code = ""
    expected: list[Message] = []
    while "{|" in marked:
        before, rest = marked.split("{|", 1)
        label, marked = rest.split("|}", 1)
        code += before
        expected.append({"position": point(code, len(code)), "label": label})
    return code + marked, expected


def inlay_hints(compiler: Path, root: Path) -> None:
    path = root / "implicit_hints.aoo"
    header = root / "implicit_hints.h"
    header.write_text("void cview(const unsigned char *p);", encoding="utf-8")
    marked = """import "C":cview;
type A { dup = auto; public u8 n; }
type Entry { public A data; }
type Short { public A p; }
type Port { public u64 port; }
enum E { Payload(A), Empty }
type Byte = u8;
type Flag = bool;
void take(~A entry) {}
void view(A entry) {}
A returnPlace(A p) { return {|dup |}p; }
A expressionBody(A p) => {|dup |}p;
Entry field(A p) => {data = {|dup |}p};
Short shorthand(A p) => {p{| = dup p|}};
Port shorthandConversion(u32 port) => {port{| = port as u64|}};
A[1] arrayElement(A p) => [ {|dup |}p];
E payload(A p) => Payload({|dup |}p);
A branch(bool c, A p, A q) => if (c) {|dup |}p else {|dup |}q;
A arm(u8 flag, A p, A q) => match flag { 1 => {|dup |}p; else => {|dup |}q; };
u64 numericBranch(bool c, u32 p, u16 q) => if (c) p{| as u64|} else q{| as u64|};
u64 numericArm(u8 flag, u32 p, u16 q) => match flag { 1 => p{| as u64|}; else => q{| as u64|}; };
u64 ordinary(u32 small) => small{| as u64|};
u64 bareSum(u8 a, u16 b) => {|(|}a{| as u16|} + b{|) as u64|};
u64 suffixOrder(u16 a, u8 b) => {|(|}a + b{| as u16|}{|) as u64|};
u64 groupedSum(u8 a, u16 b) => (a{| as u16|} + b){| as u64|};
u64 explicitlyTyped() => 1u32{| as u64|};
u8*? pointer(u8!* p) => p{| as u8*?|};
u8[] slice(u8![] p) => p{| as u8[]|};
u8 subscript(u8[] p, u16 k) => p[k{| as usize|}];
u8[] bounds(u8[] p, u16 k, u8 end) => p[k{| as usize|}..end{| as usize|}];
u8 withoutLiteral(u8[] p) => p[1 + 2];
u8[] withoutString() => "hello";
u32 noPrvalue(A p, Byte num, Flag c) {
    A v = A{n = 1};
    A x = dup p;
    u32 k = 1 + 2;
    Byte byte = num;
    Flag copied = c;
    take(~v);
    view(x);
    return k;
}
void consumption(A p, A q, A![] dst, A![] src, u8!* ptr) {
    A! to = {|dup |}p;
    to = {|dup |}q;
    take({|dup |}p);
    dst[0] := {|dup |}q;
    dst[1] := src[0];
    cview({|dup |}ptr);
}
u8* unwrap(A p, u8*? ptr) {
    auto {n} = p;
    Entry entry = {data = A{n = n}};
    Entry spread = {... = entry};
    u8* nonnull = ptr??;
    u8* fromElse = ptr else return nonnull;
    return {|dup |}fromElse;
}
enum NumberResult { Value(u32), else: Missing }
u64 widenUnwrap(~NumberResult value, u16 fallback) => {|(|}value else fallback{| as u32|}{|) as u64|};
void acceptNumber(u32 n) {}
void unwrapArgument(~NumberResult value, u16 fallback) {
    acceptNumber(value else fallback{| as u32|});
}
u8* literalCast(u8!* q) => q as u8*;
u8[4] arrayCopy(u8[4] a) => {|dup |}a;
usize..usize rangeCopy(usize..usize a) => {|dup |}a;
[]u8() closureCopy([]u8() f) => {|dup |}f;
[u8*]u8() capture(u8* p) => [u8* captured = {|dup |}p] u8 () => *captured;
u64 unicode(u32 𐐀n) => /* 😺 */ 𐐀n{| as u64|};
"""
    code, expected = marked_hints(marked)
    path.write_bytes(code.encode())
    programs: list[Message] = [{"name": "Hints", "arguments": [path.name, header.name, "--no-std"]}]
    with server(compiler, root, programs) as client:
        check(client.capabilities["inlayHintProvider"] is True, repr(client.capabilities))
        client.open(path, code)
        problems = client.diagnostics(path)
        check(not problems, repr(problems))
        found = hints(client, path, code)
        check(found == expected, f"missing: {[x for x in expected if x not in found]}\nextra: {[x for x in found if x not in expected]}\n{found!r}")
        line = code.index("u64 unicode")
        check(hints(client, path, code, span(code, line, code[line:])) == expected[-1:], "UTF-16 subrange")
        end = code.index(";", line)
        check(not hints(client, path, code, span(code, line, code[line:end])), "range endpoint was included")
        rewritten = marked.replace("{|", "").replace("|}", "")
        client.edit(path, 2, rewritten)
        problems = client.diagnostics(path, 2)
        check(not problems, f"inserting the displayed hints produced diagnostics: {problems!r}")
        left = hints(client, path, rewritten)
        check(not left, f"hints survived their explicit spelling: {left!r}")

        broken, surviving = marked_hints("""u64 first(u32 n) => n{| as u64|};
u64 typeError(bool b) => b;
u64 parseError(u32 n) => n + ;
u64 last(u32 n) => n{| as u64|};
""")
        client.edit(path, 3, broken)
        issues = client.diagnostics(path, 3)
        check(any(x["code"].startswith("type.") for x in issues) and any(x["code"].startswith("parse.") for x in issues), repr(issues))
        check(hints(client, path, broken) == surviving, "an error removed an unrelated hint")


def closure_captures(compiler: Path, root: Path) -> None:
    path = root / "closure_captures.aoo"
    code = """type Box { public [u64!]u64() cb; }
u64 sample(u64 base) {
    auto! next = [u64! count = base] u64 () { count++; return count; };
    auto nested = [base] u64 () {
        auto inner = [base] u64 () => base;
        return inner();
    };
    auto read = &next;
    auto ptr = &next!;
    ([u64!]u64())[1]! list = [[u64! n = 0] u64 () { n++; return n; }];
    Box! box = {cb = [u64! number = 9] u64 () { number++; return number; }};
    u64() shared = ([u64! running = 0] u64 () { running++; return running; }) as auto;
    return next() + box.cb() + shared() + nested() + (*ptr)() + list[0]();
}
T specialized<type T>(T genericBase) {
    auto echo = [genericBase] T () => genericBase;
    return echo();
}
u64 widen(u32 n) => ([u64 x = n] u64 () => x)();
i32 main() => specialized<i32>(9) + sample(3) as i32;
"""
    path.write_bytes(code.encode())
    with server(compiler, root) as client:
        client.open(path, code)
        uri = path.as_uri()
        for version, facts in ((1, "i32"), (2, "u8")):
            if version == 2:
                code = code.replace("specialized<i32>(9)", "specialized<u8>(9) as i32")
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for snippet, word, target, signature in (
                ("count = base", "count", "count = base", "(capture) u64! count"),
                ("return count", "count", "count = base", "(capture) u64! count"),
                ("[base] u64 () {", "base", "sample(u64 base)", "(capture) auto base\n\nauto = u64"),
                ("[base] u64 () =>", "base", "[base] u64 () {", "(capture) auto base\n\nauto = u64"),
                ("=> base;", "base", "[base] u64 () =>", "(capture) auto base\n\nauto = u64"),
                ("[genericBase] T", "genericBase", "(T genericBase)", f"(capture) auto genericBase\n\nauto = {facts} if (T = {facts})"),
                ("=> genericBase;", "genericBase", "[genericBase] T", f"(capture) auto genericBase\n\nauto = {facts} if (T = {facts})"),
            ):
                at = code.index(snippet) + snippet.index(word)
                dest = code.index(target) + target.index(word)
                hover(client, uri, code, at, word, signature)
                check(definition(client, uri, code, at) == {"uri": uri, "range": span(code, dest, word)}, snippet)

            styles: dict[tuple[int, int], set[str]] = {}
            colors = token_map(client, uri, code, styles)
            for snippet, word, modified in (
                ("next() +", "next", True), ("box.cb()", "box", False), ("cb() +", "cb", True),
                ("&next;", "next", False), ("shared() +", "shared", False), ("nested() +", "nested", False),
                ("ptr)()", "ptr", True), ("list[0]()", "list", True),
            ):
                location = point(code, code.index(snippet) + snippet.index(word))
                key = location["line"], location["character"]
                check(colors[key].text == word and ("aooModification" in styles[key]) == modified, repr((snippet, styles[key])))
            label: Message = {"position": point(code, code.index("x = n]") + len("x = n")), "label": " as u64"}
            check(label in hints(client, path, code), "capture initializer lost its conversion hint")


def generic_inlay_hints(compiler: Path, root: Path) -> None:
    path = root / "generic_implicit_hints.aoo"
    marked = """T* pointer<type T>(T* p) => {|dup |}p;
T![] storage<type T>(T![] s) => {|dup |}s;
T[] immutable<type T>(T![] s) => s{| as T[]|};
T*? nullable<type T>(T!* p) => p{| as T*?|};
T dependent<type T>(~T p) => p;
T[] variable<type T, type U>(U s) => s;
u64 widening<type T>(u32 n) => n{| as u64|};
type Box<type T> { public T* p; public T[] s; }
Box<T> packed<type T>(T* p, T![] s) => {p{| = dup p|}, s{| = s as T[]|}};
type CopyBox<type T> { dup = auto; public T value; }
CopyBox<T> copyBox<type T>(CopyBox<T> value) => value;
T[2] copyArray<type T>(T[2] value) => value;
"""
    code, expected = marked_hints(marked)
    path.write_bytes(code.encode())
    source = code
    with server(compiler, root) as client:
        for version, calls in enumerate((
            "",
            "pointer<u8>(p); storage<u8>(s); immutable<u8>(s); nullable<u8>(mut); dependent<u8>(0); variable<u8, u8![]>(s); widening<u8>(n); packed<u8>(p, s); copyBox<u8>({value = 1}); copyArray<u8>([1, 2]);",
            "pointer<u8>(p); pointer<u16>(p16); storage<u8>(s); storage<u16>(s16); immutable<u8>(s); immutable<u16>(s16); "
            "nullable<u8>(mut); nullable<u16>(mut16); dependent<u8>(0); dependent<u16>(0); variable<u8, u8![]>(s); "
            "variable<u8, u8[]>(s as u8[]); widening<u8>(n); packed<u8>(p, s); widening<u16>(n); packed<u16>(p16, s16); copyBox<u16>({value = 1}); copyArray<u16>([1, 2]);",
        ), 1):
            source = code + ("void use(u8* p, u16* p16, u8![] s, u16![] s16, u8!* mut, u16!* mut16, u32 n) { " + calls + " }" if calls else "")
            if version == 1:
                client.open(path, source)
            else:
                client.edit(path, version, source)
            diagnostics = client.diagnostics(path, version)
            check(not diagnostics, repr(diagnostics))
            check(hints(client, path, source) == expected, f"version {version}: {hints(client, path, source)!r}")
        explicit = marked.replace("{|", "").replace("|}", "") + source[len(code):]
        client.edit(path, 4, explicit)
        check(not (diagnostics := client.diagnostics(path, 4)), repr(diagnostics))
        check(not hints(client, path, explicit), "generic hints survived their explicit spelling")


def branch_inlay_hints(compiler: Path, root: Path) -> None:
    path = root / "branch_inlay_hints.aoo"
    marked = """enum Result { Ok(u8*), else: Missing, Other }
trait Feature {}
trait Feature in u8 {}
bool hasFeature() => Feature in u8;
u64 widened(bool c, u32 x, u32 y) => if (c) x{| as u64|} else y{| as u64|};
u8*? nullable(bool c, u8!* x, u8!* y) => if (c) x{| as u8*?|} else y{| as u8*?|};
u8[] readable(bool c, u8![] x, u8![] y) => if (c) x{| as u8[]|} else y{| as u8[]|};
i64 matched(u8 k, i32 x, i32 y) => match k { 0 => x{| as i64|}; else => y{| as i64|}; };
void recover(u8*? q, u8* p, u8!* m, ~Result r) {
    u8* direct = q else {|dup |}p;
    u8* block = q else { break {|dup |}p; };
    u8* cast = q else m{| as u8*|};
    u8* recoveredMatch = r else match { Missing => {|dup |}p; Other => m{| as u8*|}; };
}
"""
    code, expected = marked_hints(marked)
    path.write_bytes(code.encode())
    with server(compiler, root) as client:
        client.open(path, code)
        check(not (diagnostics := client.diagnostics(path)), repr(diagnostics))
        check((actual := hints(client, path, code)) == expected, f"{actual!r} != {expected!r}")
        explicit = marked.replace("{|", "").replace("|}", "")
        client.edit(path, 2, explicit)
        check(not (diagnostics := client.diagnostics(path, 2)), repr(diagnostics))
        check(not hints(client, path, explicit), "branch hints survived their explicit spelling")


def pending_branch_inlay_hints(compiler: Path, root: Path) -> None:
    path = root / "pending_inlays.aoo"
    body = "Q g = {a = 1}; Q h = {|dup |}g; u8* r = w{| as u8*|};"
    marked = """type Q { dup = auto; public u8 a; }
enum Choice { Yes(u8), No }
u8* identity(u8!* w) => w{| as u8*|};
""" + f"""void statementMatch<u8 N>(u8!* w) {{ match N {{ 0 {{}} else {{ {body} }} }}; }}
void statementIf<u8 N>(u8!* w) {{ if N == 0 {{}} else {{ {body} }} }}
void valueMatch<u8 N>(u8!* w) {{ auto x = match N {{ 0 => identity(w); else {{ {body} break identity(w); }} }}; }}
void valueIf<u8 N>(u8!* w) {{ auto x = if (N == 0) identity(w) else if (N == 1) {{ {body} break identity(w); }} else identity(w); }}
void payload<Choice C>(u8!* w) {{ match C {{ Yes(n) {{ {body} }} No {{}} }}; }}
""" + """u8* arrowMatch<u8 N>(u8!* w) => match N { 0 => identity(w); else => w{| as u8*|}; };
u8* arrowIf<u8 N>(u8!* w) => if (N == 0) identity(w) else w{| as u8*|};
"""
    base, expected = marked_hints(marked)
    first = """void first(u8!* w) {
    statementMatch<0>(w); statementIf<0>(w); valueMatch<0>(w); valueIf<0>(w);
    payload<No>(w); arrowMatch<0>(w); arrowIf<0>(w);
}
"""
    second = first.replace("first", "second").replace("<0>", "<1>").replace("<No>", "<Yes(2)>")
    path.write_text(base, encoding="utf-8")
    program = {"name": "pending branch hints", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program]) as client:
        for version, use in enumerate(("", first, second, first + second), 1):
            code = base + use
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not any(issue["severity"] == 1 for issue in issues), repr(issues))
            actual = hints(client, path, code, span(base, 0, base))
            check(actual == expected, f"version {version}: expected {expected!r}, got {actual!r}")


def invariant_generic_hints(compiler: Path, root: Path) -> None:
    path = root / "invariant_hints.aoo"
    prelude = """type In { dup = auto; public u8 value; }
type W<type T> { dup = auto; public T item; }
type Holder { public In i; public u64 k; }
enum Opt { Some(u8*), None }
void takeIn(~In item) {}
void take(~u8* item) {}
void view(u8* item) {}
u8* pass(u8* item) => dup item;
"""
    params = "bool c, In i, W<u8> w, u32 k, u64 g, u8* q, u8!* p, u8*? z, u8*![] dst, u64!* tp"
    args = "c, i, w, k, g, q, p, z, dst, tp"
    body = """{
    In a = {|dup |}i;
    W<u8> b = {|dup |}w;
    takeIn({|dup |}i);
    Holder h = {i = {|dup |}i, k = k{| as u64|}};
    Holder sh = {i{| = dup i|}, k{| = k as u64|}};
    In[1] arr = [ {|dup |}i];
    Opt o = Some({|dup |}q);
    u64! total = k{| as u64|};
    if k{| as u64|} < g { total += k{| as u64|}; }
    if k{| as u64|} == g { total += 1; }
    if q{| as u8*?|} == z { total += 2; }
    for usize x in 0..k{| as usize|} { total += 1; }
    u8 indexed = p[k{| as usize|}];
    u8* offset = q + k{| as usize|};
    u64 shifted = {|(|}k << 2u8{|) as u64|};
    u64 parens = (k + 1){| as u64|};
    *tp = k{| as u64|};
    auto sum = *tp + k{| as u64|};
    u8* recovered = z else p{| as u8*|};
    u8* fallback = z else {|dup |}q;
    u8* fromBlock = z else { break {|dup |}q; };
    u8* choice = if (c) {|dup |}q else {|dup |}offset;
    u8* arm = match k { 0 => {|dup |}choice; else => {|dup |}q; };
    u8*? optional = p{| as u8*?|};
    u8*! changed = {|dup |}q;
    changed = {|dup |}offset;
    dst[0] := {|dup |}q;
    dst[1] := dst[0];
    take({|dup |}q);
    view(q);
    take(pass(q));
    take(dup q);
    take(~changed);
    auto captured = [u8* v = {|dup |}q] u8* () => {|dup |}v;
    u64 widened = 1u32{| as u64|};
    u64 noLiteralHint = 1 + 2;
}
"""
    variants: list[tuple[str, str, bool]] = [("", "", False)]
    variants.extend(("<type T>", "sample<u8>(" + args + ");" + extra, False)
                    for extra in ("", "sample<u16>(" + args + ");"))
    variants.insert(1, ("<type T>", "", False))
    variants.append(("", "", True))
    variants.extend(("<type T>", calls, True) for calls in (
        "",
        "Harness<u8> h = {unit = i}; h.sample(" + args + ");",
        "Harness<u8> h = {unit = i}; h.sample(" + args + "); Harness<u16> j = {unit = i}; j.sample(" + args + ");",
    ))
    reference: dict[bool, list[Message]] = {}
    with server(compiler, root) as client:
        for version, (params_type, calls, method) in enumerate(variants, 1):
            if method:
                prefix = f"{prelude}type Harness{params_type} {{ public In unit; public void sample(self, {params}) "
                marked_body = body.replace("    In a = ", "    In member = {|dup |}self.unit;\n    In a = ", 1)
                suffix = "}\n"
            else:
                prefix = f"{prelude}void sample{params_type}({params}) "
                marked_body, suffix = body, ""
            if calls:
                suffix += f"void instantiate({params}) {{ {calls} }}\n"
            plain, expected = marked_hints(marked_body)
            source = prefix + plain + suffix
            if version == 1:
                path.write_bytes(source.encode())
                client.open(path, source)
            else:
                client.edit(path, version, source)
            check(not (diagnostics := client.diagnostics(path, version)), f"variant {version}: {diagnostics!r}")
            actual = hints(client, path, source, span(source, len(prefix), plain))
            origin = point(source, len(prefix))
            relative: list[Message] = []
            for item in actual:
                pos = item["position"]
                line = pos["line"] - origin["line"]
                column = pos["character"] - (origin["character"] if line == 0 else 0)
                relative.append({"position": {"line": line, "character": column}, "label": item["label"]})
            check(relative == expected, f"variant {version} missing {[x for x in expected if x not in relative]} "
                  f"extra {[x for x in relative if x not in expected]} actual {relative!r}")
            check(relative == reference.setdefault(method, relative), f"variant {version} diverged from the ordinary check")


def partial_instance_hints(compiler: Path, root: Path) -> None:
    path = root / "partial_instance_hints.aoo"
    code, expected = marked_hints("""void selected<type T>(u32 n, u8* ptr) {
    if T == u8 {
        u64 large = n{| as u64|};
        u8* copy = {|dup |}ptr;
    }
}
""")
    path.write_bytes(code.encode())
    with server(compiler, root) as client:
        for version, calls in enumerate(("", "selected<u8>(n, p);", "selected<u16>(n, p);",
                                         "selected<u8>(n, p); selected<u16>(n, p);", ""), 1):
            source = code + (f"void use(u32 n, u8* p) {{ {calls} }}" if calls else "")
            if version == 1:
                client.open(path, source)
            else:
                client.edit(path, version, source)
            check(not (diagnostics := client.diagnostics(path, version)), repr(diagnostics))
            actual = hints(client, path, source)
            check(actual == expected, f"variant {version}: {actual!r}")


def inlay_refresh(compiler: Path, root: Path) -> None:
    path = root / "refresh_hints.aoo"
    code, expected = marked_hints("u64 widened(u32 n) => n{| as u64|};")
    path.write_text(code, encoding="utf-8")
    capability: Message = {"workspace": {"inlayHint": {"refreshSupport": True}}}
    with server(compiler, root, capabilities=capability) as client:
        client.open(path, code)
        for version in (1, 2):
            check(not client.diagnostics(path, version), "unexpected refresh fixture diagnostics")
            request = client.receive()
            check(request.get("method") == "workspace/inlayHint/refresh" and "id" in request, repr(request))
            client.reply(request)
            check(hints(client, path, code) == (expected if version == 1 else []), "stale hints after refresh")
            if version == 1:
                code = code.replace("u32", "u64")
                client.edit(path, 2, code)


def standard_inlay_hints(compiler: Path) -> None:
    path = ROOT / "std/container/array.aoo"
    source = path.read_text(encoding="utf-8")
    marked = source.replace("return self.storage;", "return {|dup |}self.storage;").replace(
        "self.storage = next;", "self.storage = {|dup |}next;").replace(
        "T[] op[..](self, usize..usize range) => self.storage[..self.count][range];",
        "T[] op[..](self, usize..usize range) => self.storage[..self.count][range]{| as T[]|};")
    _, expected = marked_hints(marked)
    check(len(expected) == 3, repr(expected))
    with server(compiler, ROOT) as client:
        client.open(path, source)
        diagnostics = client.diagnostics(path)
        check(not diagnostics, repr(diagnostics))
        check(hints(client, path, source) == expected, repr(hints(client, path, source)))