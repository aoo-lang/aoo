"""Check contextual construction, compile-time use points and diagnostic directives."""

from pathlib import Path

from test_frontend import check, diagnostic_messages, run
from type_checks.completeness import expect_messages, verify


def check_value_completeness(executable: Path) -> None:
    for shipped_std in (False, True):
        ok = (
            'enum Color { Red, Blue }\n'
            'bool choose(Color c, bool b, u8 k) => c == (if (b) Red else Blue) && '
            '(match k { 0 => Red; else => Blue; }) == c;',
            'bool choose(u16[] s, bool b, u8 k) => s == (if (b) "😀" else "😎") && '
            '(match k { 0 => "😀"; else => "😎"; }) == s;',
            'type D { public u16 n; u16* op[]<usize N>(self, u16[N] text) => &self.n; }\n'
            'u16 get(D x) => x["😀"];',
            'void supported() if #target:os == Windows {}\nvoid use() { supported(); }',
            'enum Result<type T> { Ok(T), Err }\nResult<void> result() => Ok(void);\n'
            'bool ready(Result<void> v) => match v { Ok(void) => true; Err => false; };',
        )
        for source in ok:
            verify(executable, source, stage="mir", shipped_std=shipped_std)

        verify(executable, 'enum Result<type T> { Ok(T), Err }\nResult<void> result() => Ok();',
               'Ok()', 'type.variant-payload', shipped_std=shipped_std)
        verify(executable, 'bool test(u8[] a, u16[] b) => a == b;', 'a == b',
               'type.comparison', shipped_std=shipped_std)
        verify(executable, 'type D { public u16 n; u16* op[]<type T>(self, T key) => &self.n; }\n'
               'u16 get(D x) => x[1];', 'x[1]', 'type.deduction-missing', shipped_std=shipped_std)
        verify(executable, 'bool test(u8[] a, u16[] b) => a == b;\n'
               'trait Compare { bool op==(self, u16[] other); }\n'
               'trait Compare in u8[] { bool op==(self, u16[] other) => self.len() == other.len(); }',
               stage="mir", shipped_std=shipped_std)
        verify(executable, 'type R { ~self {} } type Pair [ public R x, y; ]\nPair make() => [R {}; 2];',
               'R {}; 2', 'own.dup-disabled', shipped_std=shipped_std)
        verify(executable, 'void finish() {}\nvoid check() { type Bytes = u8[if (finish() == finish()) 1 else 2]; }',
               'if (finish()', 'type.array-length', shipped_std=shipped_std)
        output = run(executable, "--emit", "types", "--literal-code",
                     "type X { public u8 n; u8* op[]<type T>(self, T key) => &self.n; "
                     "u8!* op[]!(self!, usize key) => &self.n!; }", shipped_std=shipped_std)
        matches = [match[7] for match, _ in diagnostic_messages(output)]
        check(matches == ["type.index-signature"], output.stderr.decode())
        defaults = ('type X { public u8 n; u8* op[]<usize M := 1>(self, usize key) => &self.n; '
                    'u8!* op[]!<usize N := 2>(self!, usize key) => &self.n!; }')
        expect_messages(executable, defaults, "types", shipped_std,
                        ('u8!* op[]!', 'error', 'type.index-signature'))
        verify(executable, defaults.replace('N := 2', 'N := 1'), shipped_std=shipped_std)


def check_array_branch_lengths(executable: Path) -> None:
    for shipped_std in (False, True):
        for element, quote in (("u8", "ab"), ("u16", "😀")):
            pairs = (('"' + quote + '"', '"' + quote + '"', '"' + quote + 'x"'),
                     ("[1, 2]", "[3, 4]", "[5, 6, 7]"),
                     ("short1", "short2", "longer"))
            for left, right, bad in pairs:
                parameters = (f"bool b, u8 k, {element}[2] short1, {element}[2] short2, "
                              f"{element}[3] longer, {element}[] s, {element}[3] a")
                for expression, marker in (("if (b) " + left + " else {}", "if (b)"),
                                            ("match k { 0 => " + left + "; else => {}; }", "else =>")):
                    for before, after in ((f"{element}[auto] result = ", ";"),
                                          ("bool result = s == (", ");"),
                                          ("bool result = (", ") == a;")):
                        prefix = f"void test({parameters}) {{ " + before
                        verify(executable, prefix + expression.replace("{}", right) + after + " }", stage="mir", shipped_std=shipped_std)
                        expect_messages(executable, prefix + expression.replace("{}", bad) + after + " }", "types", shipped_std,
                                        (marker, "error", "type.branch-value"))
        nested = "void test(bool b) { u8[auto][auto] x = if (b) [[1], [2]] else "
        output = run(executable, "--emit", "mir", "--literal-code", nested + "[[3], [4]]; }", shipped_std=shipped_std)
        check(output.returncode == 0 and b'"name":"x","type":"u8[1][2]"' in output.stdout
              and b"[auto]" not in output.stdout, output.stderr.decode() + output.stdout.decode())
        expect_messages(executable, nested + "[[3, 4], [5, 6]]; }", "types", shipped_std,
                        ("if (b)", "error", "type.branch-value"))
        for element in ("u8", "i32"):
            verify(executable, f"bool same({element}[] x, {element}[] y, bool b, u8 k) => "
                   "x == (if (b) [] else y) && (match k { 0 => y; else => []; }) == x;",
                   stage="mir", shipped_std=shipped_std)


def check_pack_use_points(executable: Path) -> None:
    key = "type Key<u8 N> {}\n"
    f = "void f<type... Ts>(bool b) { u8 n = 2; for type T in Ts { BODY } Key<n> k {}; }\n"
    cases = (
        ("if b { u8* p = &n; return; }", "u8, u16", True),
        ("if b { u8* p = &n; }", "", True),
        ("if b { u8* p = &n; }", "u8", False),
        ("if T == u8 { u8* p = &n; }", "u16, u32", True),
        ("if T == u8 { u8* p = &n; }", "u8, u16", False),
        ("if T == u8 { u8* p = &n; }", "u16, u8", False),
        ("if T == u8 { u8* p = &n; } else if b { return; }", "u8, u16", False),
        ("if b { u8* p = &n; continue; }", "u8, u16", False),
        ("if b { u8* p = &n; break; }", "u8, u16", False),
    )
    for shipped_std in (False, True):
        verify(executable, key + f.replace("BODY", "if T == u8 { u8* p = &n; }"),
               stage="mir", shipped_std=shipped_std)
        for body, pack, valid in cases:
            source = key + f.replace("BODY", body) + f"void use(bool b) {{ f<{pack}>(b); }}"
            if valid:
                verify(executable, source, stage="mir", shipped_std=shipped_std)
            else:
                expect_messages(executable, source, "types", shipped_std, ("n> k", "error", "type.comptime-value"))
        earlier = ("void f<type... Ts>() { u8 n = 2; for type T in Ts { "
                   "if T == u16 { Key<n> k {}; } else { auto p = &n; EXIT } } }\n")
        for exit_statement, pack, valid in (("", "u16, u8", True), ("", "u8, u16", False),
                                             ("return;", "u8, u16", True), ("continue;", "u8, u16", False),
                                             ("break;", "u8, u16", True)):
            source = key + earlier.replace("EXIT", exit_statement) + f"void use() {{ f<{pack}>(); }}"
            if valid:
                verify(executable, source, stage="mir", shipped_std=shipped_std)
            else:
                expect_messages(executable, source, "types", shipped_std, ("n> k", "error", "type.comptime-value"))


def check_comptime_use_points(executable: Path) -> None:
    valid = (
        'void f() { usize n = 2; type A = u8[n]; auto p = &n; }',
        'void f() { usize n = 2; if false { auto p = &n; } type A = u8[n]; }',
        'void f(u8 k) { usize n = 2; match k { 0 { auto p = &n; } else { type A = u8[n]; } }; }',
        'void f(bool flag) { usize n = 2; if flag { auto p = &n; return; } type A = u8[n]; }',
        'void f(bool flag, bool other) { usize n = 2; if flag { auto p = &n; '
        'if other { return; } else { return; } } type A = u8[n]; }',
        'void f(bool flag) { usize n = 2; for 0..1 { if flag { auto p = &n; } else { break; } return; } type A = u8[n]; }',
        "void f(bool flag) { usize n = 2; 'exit: if true { if flag { auto p = &n; break 'exit; } type A = u8[n]; } }",
        'void f() { for 0..2 { usize n = 2; type A = u8[n]; auto p = &n; } }',
        'type Flag<u8 N> {}\nvoid f() { type A = Flag<(1..3).end>; }',
    )
    invalid = (
        'void f() { usize n = 2; auto p = &n; type A = u8[n]; }',
        'void f() { usize n = 2; for 0..2 { type A = u8[n]; auto p = &n; } }',
        'void f() { usize n = 2; for 0..2 { type A = u8[n]; if false { auto p = &n; } } }',
        'void f(bool flag) { usize n = 2; if flag { auto p = &n; } type A = u8[n]; }',
        'void f(bool flag) { usize n = 2; for 0..1 { auto p = &n; if flag { break; } return; } type A = u8[n]; }',
        "void f(bool flag) { usize n = 2; 'exit: if true { auto p = &n; if flag { break 'exit; } return; } type A = u8[n]; }",
    )
    for shipped_std in (False, True):
        for source in valid:
            verify(executable, source, stage="mir", shipped_std=shipped_std)
        for source in invalid:
            start = source.index("[n]") + 1
            output = run(executable, "--emit", "types", "--literal-code", source, shipped_std=shipped_std)
            matches = [(int(match[3]), match[7]) for match, _ in diagnostic_messages(output) if match[6] == "error"]
            check(matches == [(start + 1, "type.array-length")], output.stderr.decode())


def check_compiler_diagnostics(executable: Path) -> None:
    silent = ('#error_if(false, Missing:type:size);\n'
              'void test() { #error_if(false, Missing:type:size); }\n'
              'void uncalled<type T>() { #error(T, Missing:type:size); }\n'
              'void use<type T>() { if T == u16 { #error(T); } }\n'
              'void selected() { use<u8>(); }')
    source = ('enum Level { Low, High }\ntrait Mark {}\ntype Named {}\n'
              'void report<type... Ts>() {\n'
              '    #error("kinds: ", Named:type:name, ":", Mark, ":", Level:High, f":{2u8}:", ...Ts);\n'
              '}\nvoid use() { report<u8, u16>(); }\n#error();')
    for shipped_std in (False, True):
        verify(executable, silent, stage="mir", shipped_std=shipped_std)
        expect_messages(executable, source, "mir", shipped_std,
                        ('#error("kinds:', 'error', 'type.compiler-error'), ('#error();', 'error', 'type.compiler-error'))
        output = run(executable, "--emit", "types", "--literal-code", source, shipped_std=shipped_std)
        text = output.stderr.decode()
        chunks = [match[8] for match, _ in diagnostic_messages(output) if match[7] == "type.compiler-error"]
        check(len(chunks) == 2 and any(not chunk for chunk in chunks), text)
        message = next(chunk for chunk in chunks if chunk)
        start = 0
        for piece in ("kinds: ", "Named", "Mark", "High", "2", "u8", "u16"):
            found = message.find(piece, start)
            check(found >= start, text)
            start = found + len(piece)
        check("In `report<u8, u16>`." in text and text.count("Instantiated here") == 1, text)
        for note in ("Message text", "Text piece", "Type piece", "Trait piece", "Primitive piece", "Enum piece"):
            check(note not in text, text)
        condition = '#error_if(1 == 1);'
        expect_messages(executable, condition, "mir", shipped_std,
                        ('#error_if', 'error', 'type.compiler-error'))
        output = run(executable, "--emit", "types", "--literal-code", condition, shipped_std=shipped_std)
        matches = diagnostic_messages(output)
        check(len(matches) == 1 and matches[0][1] == "The condition `1 == 1` is true."
              and "note:" not in output.stderr.decode(), output.stderr.decode())
        expect_messages(executable, 'void bad(u8 n) { #error(f"fwa{n}"); }', "mir", shipped_std,
                        ('n}"', 'error', 'type.compiler-message'))
        expect_messages(executable, 'void done() { return; #error("after return"); }', "types", shipped_std,
                        ('#error', 'warning', 'flow.unreachable'), ('#error', 'error', 'type.compiler-error'))


def check_generic_compile_time_errors(executable: Path) -> None:
    declared = 'type Key<u8 N> {}\nu8 c<u8 N> = N;\n'
    body = ('void bad<type T>(bool b, u8 n) {\n'
            '    #error_if(b); #error_if(3); #error_if();\n'
            '    type A = u8[n]; Key<n> k {}; u8 x = c<n>;\n'
            '}\n')
    calls = 'void use(bool b, u8 n) { bad<u8>(b, n); bad<u16>(b, n); }'
    for shipped_std in (False, True):
        for tail in ("", calls):
            text = declared + body + tail
            expect_messages(executable, text, "types", shipped_std,
                            ("b);", "error", "type.compiler-condition"),
                            ("3);", "error", "type.condition"),
                            ("();", "error", "type.compiler-condition"),
                            ("n];", "error", "type.array-length"),
                            ("n> k", "error", "type.comptime-value"),
                            ("n>;", "error", "type.comptime-value"))
            output = run(executable, "--emit", "types", "--literal-code", text, shipped_std=shipped_std)
            check("Instantiated here" not in output.stderr.decode(), output.stderr.decode())
        slow = ('void delayed<type T>(bool b, u8 n) {\n'
                '    if T == u16 { #error_if(b); Key<n> k {}; }\n'
                '    #error_if(T == u32);\n'
                '}\n'
                'void unused<type T>() { #error_if(true); }\n')
        verify(executable, declared + slow, stage="mir", shipped_std=shipped_std)
        verify(executable, declared + slow + 'void use(bool b, u8 n) { delayed<u8>(b, n); }',
               stage="mir", shipped_std=shipped_std)
        expect_messages(executable, declared + slow + 'void use(bool b, u8 n) { delayed<u16>(b, n); }',
                        "types", shipped_std, ("b);", "error", "type.compiler-condition"),
                        ("n> k", "error", "type.comptime-value"))
        expect_messages(executable, declared + slow + 'void use(bool b, u8 n) { delayed<u32>(b, n); }',
                        "types", shipped_std, ("#error_if(T == u32)", "error", "type.compiler-error"))
        verify(executable, declared + 'void ok<type T>(T x) { type A = u8[x:type:size]; Key<2> k {}; u8 y = c<2>; } '
               'void use() { ok<u16>(4); }', stage="mir", shipped_std=shipped_std)
        verify(executable, 'u8 global = 0; type Address<u8* P> {} void f<type T>() { Address<&global> a {}; } '
               'void use() { f<u8>(); }', stage="mir", shipped_std=shipped_std)
        for condition in ("b && T == u8", "T == u8 && b"):
            source = f"void f<type T>(bool b) {{ #error_if({condition}); }}"
            for tail in ("", "void use(bool b) { f<u8>(b); f<u16>(b); }"):
                expect_messages(executable, source + tail, "types", shipped_std,
                                (condition, "error", "type.compiler-condition"))
        selected = "void f<type T>(bool b) { #error_if(if (T == u8) b else false); }"
        verify(executable, selected + "void use(bool b) { f<u16>(b); }", stage="mir", shipped_std=shipped_std)
        expect_messages(executable, selected + "void use(bool b) { f<u8>(b); }", "types", shipped_std,
                        ("if (T == u8)", "error", "type.compiler-condition"))


def check_enum_equality_cache(executable: Path) -> None:
    for generic in (False, True):
        parameters = "<type T>" if generic else ""
        arguments = "<T>" if generic else ""
        concrete = "<u8>" if generic else ""
        graph = "\n".join(
            f"enum E{i}{parameters} {{ Empty, "
            + ", ".join(f"Link{j}(E{j}{arguments}[])" for j in range(10) if i != j) + " }"
            for i in range(10)
        )
        compare = f"\nbool same(E0{concrete} a, E0{concrete} b) => a == b;"
        verify(executable, graph + compare, stage="mir")
        bad = "type NoEquality {}\n" + graph.replace("enum E8" + parameters + " { Empty,",
                                                     "enum E8" + parameters + " { Empty, Unsupported(NoEquality),")
        verify(executable, bad + compare, "a == b", "type.comparison")
        chain = f"enum E0{parameters} {{ Value({'T' if generic else 'u8'}) }}\n" + "\n".join(
            f"enum E{i}{parameters} {{ Left(E{i-1}{arguments}), Right(E{i-1}{arguments}) }}"
            for i in range(1, 23)
        )
        verify(executable, chain + f"\nbool same(E22{concrete} a, E22{concrete} b) => a == b;", stage="types")


def check_parametric_address_diagnostics(executable: Path) -> None:
    declarations = "u8 a = 1; u8 b = 1; "
    invalid = "bool same<u8* P> = P == &a; "
    use = "void f() { auto x = same<&a>; auto y = same<&b>; } "
    dependent = "bool same<type T, T P> = P == P; "
    for shipped_std in (False, True):
        for tail in (invalid, invalid + use, use + invalid):
            verify(executable, declarations + tail, "P == &a", "type.constant-initializer",
                   stage="mir", shipped_std=shipped_std)
        verify(executable, 'u8[] text<type T> = T:type:name; u8[] bad = text<u8>;',
               'T:type:name', 'type.constant-initializer', shipped_std=shipped_std)
        verify(executable, dependent, stage="mir", shipped_std=shipped_std)
        verify(executable, dependent + "bool valid = same<u8, 1>;", stage="mir", shipped_std=shipped_std)
        verify(executable, declarations + dependent + "bool invalid = same<u8*, &a>; bool valid = same<u8, 1>;",
               "P == P", "type.address-constant", stage="mir", shipped_std=shipped_std)