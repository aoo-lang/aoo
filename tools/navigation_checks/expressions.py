from __future__ import annotations

from pathlib import Path

from test_frontend import ROOT, check
from lsp_checks.client import server

from .support import Token, point, span, token_map, hover_text, check_use, MARKDOWN, exact


def expression_hovers(compiler: Path, root: Path) -> None:
    path = root / "values.aoo"
    source = """void sample<type T, usize N := 2>(T![] items, void*? raw, T..=T r, T val) {
    T!*? ptr = raw as T!*?;
    T!* dst = ptr??;
    usize size = items.len();
    auto p = items.ptr();
    auto field = r.start;
    auto st = r.end;
    auto slice = items[..];
    auto tail = items[1..];
    auto part = items[..=2];
    auto bounds = val..=val;
    T a = 5;
    auto b = 6 as T;
    auto tmp = val;
    auto x = tmp as u64;
    i32 k = -5;
    u64 big = 1 << 40;
    u8[] path = "abc";
    u16[] smile = "😀";
    auto name = c"abc";
    auto ch = 'a';
    auto yes = true;
    i32*? nope = void;
    f32 ratio = 7 / 2;
    f32 rounded = 16777217f32;
    0x7F;
    auto nn = 1 < 2;
    if yes { pair(1, 2); } else { pair(3, 4); }
}
void pair(u8 a, u8 b) {}
void other(usize..usize range, i32*? address) {
    auto n = range.start;
    auto data = address??;
    u32[3] numbers = [1, 2, 3];
    auto slice = numbers[..];
    auto inclusive = 1..=5;
    auto half = 0..10;
}
"""
    calls = ("void one(u8![] a) { sample<u8>(a, void, 1..=3, 2); }\n",
             "void two(u32![] b) { sample<u32>(b, void, 1..=3, 2); }\n")
    inferred = "Type inferred from context."
    exclusive = "Includes start, excludes end."
    inclusive = "Includes start and end."
    builtin = "Built-in operator."
    with server(compiler, root, capabilities=MARKDOWN) as client:
        for version in (1, 2, 3):
            code = source + "".join(calls[:version - 1])
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            discarded = "pair(3, 4);"
            check(len(issues) == 1 and issues[0]["code"] == "flow.unreachable" and issues[0]["severity"] == 2
                  and issues[0]["tags"] == [1] and issues[0]["message"] == "Unreachable code. The condition is always true."
                  and issues[0]["range"] == span(code, code.index(discarded), discarded), repr(issues))
            exact(client, path, code, "raw as", "as", "void*?:op T!*?(~self)", builtin, expression="void*? as T!*?")
            exact(client, path, code, "ptr??", "??", "T!*?:op T!*(~self)", builtin, expression="T!*? as T!*")
            exact(client, path, code, "address??", "??", "i32*?:op i32*(~self)", builtin, expression="i32*? as i32*")
            for snippet, word, declaration, docs in (
                ("items.len", "len", "usize T![]:len(self)", "Built-in method."),
                ("items.ptr", "ptr", "T!* T![]:ptr(self)", "Built-in method."),
                ("r.start", "start", "(field) T T..=T:start", "Built-in field."),
                ("r.end", "end", "(field) T T..=T:end", "Built-in field."),
                ("T..=T", "..=", "T..=T", inclusive),
                ("val..=val", "..=", "T..=T", inclusive),
                ("T a = 5", "5", "(literal) T = 5", inferred),
                ("6 as T", "6", "(literal) T = 6", inferred),
                ("6 as T", "as", "(literal) T = 6", inferred),
            ):
                exact(client, path, code, snippet, word, declaration, docs)
            for snippet, word, declaration, docs in (
                ("items[..]", "..", "usize..usize", exclusive + "\n\nstart = 0\n\nend = items.len()"),
                ("items[1..]", "..", "usize..usize", exclusive + "\n\nend = items.len()"),
                ("items[..=2]", "..=", "usize..=usize", inclusive + "\n\nstart = 0"),
                ("numbers[..]", "..", "usize..usize", exclusive + "\n\nstart = 0\n\nend = 3"),
                ("usize..usize", "..", "usize..usize", exclusive),
                ("1..=5", "..=", "u8..=u8", inclusive),
                ("0..10", "..", "u8..u8", exclusive),
                ("range.start", "start", "(field) usize usize..usize:start", "Built-in field."),
                ('"abc"', '"abc"', "(literal) u8[]", "Type inferred from context, otherwise `u8[3]`.\nLength: 3"),
                ('"😀"', '"😀"', "(literal) u16[]", "Type inferred from context, otherwise `u8[4]`.\nLength: 2"),
                ('c"abc"', 'c"abc"', "(literal) u8*", "Length: 3 (excluding the terminating zero)."),
                ("'a'", "'a'", "(literal) u8 = 97", ""),
                ("true", "true", "(literal) bool = true", ""),
                ("nope = void", "void", "(literal) i32*? = void", "The null value of a nullable pointer. It points to no object."),
                ("0x7F", "0x7F", "(literal) u8 = 127", "Smallest integer type that holds the value."),
                ("16777217f32", "16777217f32", "(literal) f32 = 16777216", ""),
            ):
                exact(client, path, code, snippet, word, declaration, docs)
            for expr, value in (("-5", "i32 = -5"), ("1 << 40", "u64 = 1099511627776"),
                                ("7 / 2", "f32 = 3.5"), ("1 < 2", "bool = true")):
                start = code.index(expr)
                exact(client, path, code, expr, expr, "(literal) " + value, "" if expr == "1 < 2" else inferred)
                for offset in range(start + 1, start + len(expr)):
                    answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset))
                    check(answer and answer["range"] == span(code, start, expr) and value in hover_text(answer), repr(answer))
            for snippet, word in (("pair(1, 2)", "("), ("pair(1, 2)", ","), ("pair(1, 2)", ")"), ("else {", "else"),
                                  ("items.len()", "."), ("true;", ";")):
                offset = code.index(snippet) + snippet.index(word)
                answer = client.request("textDocument/hover", textDocument={"uri": path.as_uri()}, position=point(code, offset))
                check(answer is None, f"{snippet}: {answer}")
            if version == 1:
                exact(client, path, code, "tmp as u64", "as", "", expression="T as u64")
            else:
                types = ("u8",) if version == 2 else ("u32", "u8")
                cases = "\n\n".join(f"if (T = {kind})\n{kind} as u64\n{kind}:op u64(~self)" for kind in types)
                exact(client, path, code, "tmp as u64", "as", cases, builtin)


def literal_ranges(compiler: Path, root: Path) -> None:
    path = root / "ranges.aoo"
    source = """void sample<type T>(u64 k) {
    u8 a = match k { 1..5 => 1; else => 0; };
    u8 b = match k { 1..=5 => 1; else => 0; };
    for usize i in 0..3 {}
    for usize j in 0..=3 {}
    for 0..7 {}
    for 0..=7 {}
}
"""
    versions = (
        source.replace("<type T>", ""),
        source,
        source + "void check() { sample<u8>(0); }\n",
        source.replace("u64 k", "T k") + "void check() { sample<u16>(0); sample<u64>(0); }\n",
    )
    inferred = "Type inferred from context."
    smallest = "Smallest integer type that holds the value."
    with server(compiler, root, capabilities=MARKDOWN) as client:
        for version, code in enumerate(versions, 1):
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for op, docs in (("..", "Includes start, excludes end."), ("..=", "Includes start and end.")):
                for first, last, name in (("1", "5", "u64"), ("0", "3", "usize"), ("0", "7", "u8")):
                    snippet = first + op + last
                    if version == 4 and name == "u64":
                        exact(client, path, code, snippet, op, "T" + op + "T", docs)
                        for word in (first, last):
                            exact(client, path, code, snippet, word, "(literal) T = " + word, inferred)
                    else:
                        exact(client, path, code, snippet, op, name + op + name, docs)
                        for word in (first, last):
                            exact(client, path, code, snippet, word, f"(literal) {name} = {word}",
                                  smallest if name == "u8" else inferred)


def receiver_hovers(compiler: Path, root: Path) -> None:
    path = root / "receivers.aoo"
    code = """type Buf<type T, usize N> {
    public T![] data;
    public T* head;
    public T*? maybe;
    public T value;
    public T[N] array;
    public void inside(self) {
        usize size = self.data.len();
        void* addr = self.head as void*;
        u16 value = self.value as u16;
        auto ptr = self.maybe??;
        auto slice = self.array[..];
        auto range = self.value..self.value;
    }
}
type Span<type T> {
    public T..T bounds;
    public T last(self) => self.bounds.end;
}
void outside(Buf<u8, 4> b, Span<u8> r) {
    usize n = b.data.len();
    void* p = b.head as void*;
    u16 v = b.value as u16;
    auto q = b.maybe??;
    auto view = b.array[..];
    auto range = b.value..b.value;
    auto last = r.bounds.end;
}
void cross<type T, usize M>(Buf<T*, M> other, T x, Buf<N := M, T := u32> fixed, Span<u32> s) {
    usize n = other.data.len();
    void* p = other.head as void*;
    u16 v = fixed.value as u16;
    auto q = other.maybe??;
    auto view = other.array[..];
    auto range = fixed.value..fixed.value;
    auto last = s.bounds.end;
}
void inferred<type T, usize N>(Buf<T, N> original) {
    auto copy = dup original;
    usize length = copy.data.len();
    auto view = copy.array[..];
}
void first(Buf<u8, 4> a) { inferred<u8, 4>(a); }
void second(Buf<u16, 8> b) { inferred<u16, 8>(b); }
void noInstances<type T>(~Buf<T, 3> original, Buf<u8[], 1> container) {
    auto inferredValue = original;
    auto a = inferredValue.data.len();
    auto b = container.value.len();
}
"""
    exclusive = "Includes start, excludes end."
    sliced = exclusive + "\n\nstart = 0\n\n"
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        check(not issues, repr(issues))
        for base, element, length in (("self", "T", "N"), ("b", "u8", "4"), ("other", "T*", "M")):
            exact(client, path, code, base + ".data.len", "len", f"usize {element}![]:len(self)", "Built-in method.")
            exact(client, path, code, base + ".head as void*", "as",
                  f"{element}*:op void*(~self)", "Built-in operator.", expression=f"{element}* as void*")
            exact(client, path, code, base + ".maybe??", "??",
                  f"{element}*?:op {element}*(~self)", "Built-in operator.", expression=f"{element}*? as {element}*")
            exact(client, path, code, base + ".array[..]", "..", "usize..usize", sliced + "end = " + length)
        exact(client, path, code, "b.value as u16", "as", "u8:op u16(~self)", "Built-in operator.", expression="u8 as u16")
        exact(client, path, code, "self.value as u16", "as", "T as u16")
        exact(client, path, code, "fixed.value as u16", "as", "u32 as u16")
        for base, span_name, element in (("self", "self", "T"), ("b", "r", "u8"), ("fixed", "s", "u32")):
            exact(client, path, code, f"{base}.value..{base}.value", "..", f"{element}..{element}", exclusive)
            exact(client, path, code, span_name + ".bounds.end", "end",
                  f"(field) {element} {element}..{element}:end", "Built-in field.")
        exact(client, path, code, "copy.data.len", "len",
              "usize T![]:len(self)", "Built-in method.")
        exact(client, path, code, "copy.array[..]", "..", "usize..usize",
              sliced + "end = N")

        # Substituting the receiver can expose a slice or leave its type
        # unknown. Neither changes the semantic tokens of the declaration.
        exact(client, path, code, "container.value.len", "len", "usize u8[]:len(self)", "Built-in method.")
        marks = token_map(client, path.as_uri(), code)
        for snippet, expected in (("inferredValue.data.len", Token("len", "method", False)), ("container.value.len", None)):
            pos = point(code, code.index(snippet) + snippet.index("len"))
            check(marks.get((pos["line"], pos["character"])) == expected, snippet)


def literal_contexts(compiler: Path, root: Path) -> None:
    inferred = "Type inferred from context."
    with server(compiler, ROOT, capabilities=MARKDOWN) as client:
        for name, cases in (
            ("container/array.aoo", (("self.reserve(1)", "1"), ("self.count == 0", "0"), ("self.storage[i - 1]", "1"))),
            ("text/string.aoo", (("0..self.len()", "0"),)),
        ):
            path = ROOT / "std" / name
            code = path.read_text("utf-8")
            client.open(path, code)
            issues = client.diagnostics(path)
            check(not issues, repr(issues))
            for snippet, word in cases:
                check(snippet in code, f"std/{name}: no literal context matching {snippet!r}")
                exact(client, path, code, snippet, word, "(literal) usize = " + word, inferred)

    path = root / "literals.aoo"
    code = """void local<type T>(i32[] arr, T value, u8* raw, usize count) {
    auto index = arr[0];
    i32[3] q = [7, 8, 9];
    auto bound = 0..arr.len();
    auto span = arr[1..2];
    auto cmp = 2 == count;
    auto minus = count - 1;
    auto ptr = raw + 1;
    i32[2][2] matrix = [[1, 2], [3, 4]];
    explicitArg<i32>(7);
    take(3, 4);
    take(b := 5, a := 6);
}
void explicitArg<type U>(U input) {}
void take(u32 a, i16 b) {}
void unknown<type F>(F fn) { fn(1); }
"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        for version in (1, 2):
            if version == 2:
                code += "void checked(i32[] items, u8* p) { local<u8>(items, 0, p, 3); }\n"
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for snippet, words, name in (
                ("arr[0]", "0", "usize"), ("[7, 8, 9]", "789", "i32"), ("0..arr.len()", "0", "usize"),
                ("[[1, 2], [3, 4]]", "1234", "i32"), ("explicitArg<i32>(7)", "7", "i32"),
                ("arr[1..2]", "12", "usize"), ("2 == count", "2", "usize"), ("count - 1", "1", "usize"),
                ("take(3, 4)", "3", "u32"), ("take(3, 4)", "4", "i16"), ("b := 5", "5", "i16"), ("a := 6", "6", "u32"),
            ):
                for word in words:
                    exact(client, path, code, snippet, word, f"(literal) {name} = {word}", inferred)
            exact(client, path, code, "fn(1)", "1", "(literal) 1")
            exact(client, path, code, "raw + 1", "1", "(literal) u8 = 1", "Smallest integer type that holds the value.")


def comptime_mutability(compiler: Path, root: Path) -> None:
    path = root / "comptime_mutability.aoo"
    source = (ROOT / "tools" / "run" / path.name).read_text(encoding="utf-8")
    with server(compiler, root) as client:
        client.open(path, source)
        diagnostics = client.diagnostics(path)
        discarded = "return 16;"
        check(len(diagnostics) == 1 and diagnostics[0]["code"] == "flow.unreachable" and diagnostics[0]["severity"] == 2
              and diagnostics[0]["tags"] == [1] and diagnostics[0]["message"] == "Unreachable code. The condition is always false."
              and diagnostics[0]["range"] == span(source, source.index(discarded), discarded), repr(diagnostics))
        marked = token_map(client, path.as_uri(), source)
        for use, word, target, signature in (
            ("=> value;", "value", "T value)", "(view) T value"),
            ("~T value) => value;", "value", "~T value)", "(local) ~T value"),
            ("sum + saved", "saved", "T saved =", "(local) T saved"),
            ("+ inferred;", "inferred", "auto inferred =", "(local) auto inferred"),
            ("sum += item;", "item", "T item in", "(view) T item"),
            ("sum += index;", "index", "T index in", "(view) T index"),
            ("return payload;", "payload", "T payload =", "(local) T payload"),
            ("readInput(self, T input) => input;", "input", "readInput(self, T input)", "(view) T input"),
            ("=> captured;", "captured", "T captured =", "(capture) T captured"),
        ):
            check_use(client, path, source, marked, use, word, target, "aooConstant", signature)
        check_use(client, path, source, marked, "value = 9", "value", "T! value)", "aooMutable", "(view) T! value")


def string_contexts(compiler: Path, root: Path) -> None:
    path = root / "strings.aoo"
    code = """void take(u8[] text) {}
void strings<type T>() {
    take("allocation failed");
    u8[] slice = "abc";
    u16[] wide = "😀";
    u16[3] units = "abc";
    auto plain = "abc";
    u8[3] fixed = "abc";
    auto cstr = c"abc";
}
"""
    with server(compiler, root, capabilities=MARKDOWN) as client:
        client.open(path, code)
        for version in (1, 2):
            if version == 2:
                code += "void run() { strings<u8>(); }\n"
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            for snippet, word, name, length, default in (
                ('take("allocation failed")', '"allocation failed"', "u8[]", 17, 17),
                ('slice = "abc"', '"abc"', "u8[]", 3, 3),
                ('wide = "😀"', '"😀"', "u16[]", 2, 4),
                ('units = "abc"', '"abc"', "u16[3]", 3, 3),
                ('plain = "abc"', '"abc"', "u8[3]", 3, None),
                ('fixed = "abc"', '"abc"', "u8[3]", 3, None),
            ):
                docs = f"Type inferred from context, otherwise `u8[{default}]`.\n" if default else ""
                exact(client, path, code, snippet, word, "(literal) " + name, docs + f"Length: {length}")
            exact(client, path, code, 'c"abc"', 'c"abc"', "(literal) u8*", "Length: 3 (excluding the terminating zero).")


def storage_grants(compiler: Path, root: Path) -> None:
    path = root / "grants.aoo"
    code = """void poke(u32! x) { x += 1; }
type Vec {
    public u32 count;
    public u32![] storage;
    u32!* op[]!(self!, usize index) => &self.storage[..self.count][index]!;
    u32* op[](self, usize index) => &self.storage[index];
    public void touch(self!) { poke(self.count!); self.storage[0] := 3; }
}
enum Num { Some(u32), None }
u32 granted(Num! tag) => match tag! { Some(y) => y; None => 0; };
void borrow<type T>(u32[4]! arr, Vec! v, u32![] s, u32!* p, Vec!* box, usize n, usize i) {
    u32! m = 0;
    poke(m!);
    auto a = &m!;
    poke(arr[1]!);
    poke(v[1]!);
    poke(s[1]!);
    auto b = &s[..n][i]!;
    poke(p[1]!);
    poke((*p)!);
    auto c = &box->count!;
    *p = 4;
    s[1] += 1;
    s[2]++;
    s[3]--;
    v.touch();
}
"""
    with server(compiler, root) as client:
        client.open(path, code)
        for version in (1, 2):
            if version == 2:
                code += """void run(u32[4]! arr, Vec! v, u32![] s, u32!* p, Vec!* box) {
    borrow<u8>(arr!, v!, s, p, box, 3, 1);
}
"""
                client.edit(path, version, code)
            issues = client.diagnostics(path, version)
            check(not issues, repr(issues))
            styles: dict[tuple[int, int], set[str]] = {}
            marked = token_map(client, path.as_uri(), code, styles)
            for snippet, name, modified in (
                ("poke(m!)", "m", True), ("&m!", "m", True), ("match tag!", "tag", True),
                ("poke(self.count!)", "count", True), ("poke(arr[1]!)", "arr", True), ("poke(v[1]!)", "v", True),
                ("poke(s[1]!)", "s", False), ("&s[..n][i]!", "s", False),
                ("&self.storage[..self.count][index]!", "storage", False),
                ("p[1]!", "p", False), ("(*p)!", "p", False), ("&box->count!", "count", False),
                ("self.storage[0] :=", "storage", True), ("*p =", "p", True), ("s[1] +=", "s", True),
                ("s[2]++", "s", True), ("s[3]--", "s", True), ("v.touch", "touch", True),
            ):
                pos = point(code, code.index(snippet) + snippet.rindex(name))
                site = (pos["line"], pos["character"])
                check(marked[site].text == name and ("aooModification" in styles[site]) == modified,
                      f"{snippet}: {marked.get(site)} {styles.get(site)}")