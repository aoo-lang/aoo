"""Check contextual construction, compile-time use points and compiler identifiers."""

from pathlib import Path

from test_frontend import check, diagnostic_messages, run
from type_checks.completeness import expect_messages, verify


def check_value_completeness(executable: Path) -> None:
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
        verify(executable, source, stage="mir")

    verify(executable, 'enum Result<type T> { Ok(T), Err }\nResult<void> result() => Ok();',
           'Ok()', 'type.variant-payload')
    verify(executable, 'bool test(u8[] a, u16[] b) => a == b;', 'a == b',
           'type.comparison')
    verify(executable, 'type D { public u16 n; u16* op[]<type T>(self, T key) => &self.n; }\n'
           'u16 get(D x) => x[1];', 'x[1]', 'type.deduction-missing')
    comparison = ('bool test(u8[] a, u16[] b) => a == b;\n'
                  'trait Compare { bool op==(self, u16[] other); }\n'
                  'trait Compare in u8[] { bool op==(self, u16[] other) => self.len() == other.len(); }')
    verify(executable, comparison, stage="mir")
    repetition = 'type R { ~self {} } type Pair [ public R x, y; ]\nPair make() => [R {}; 2];'
    verify(executable, repetition, 'R {}; 2', 'own.dup-disabled')
    verify(executable, 'void finish() {}\nvoid check() { type Bytes = u8[if (finish() == finish()) 1 else 2]; }',
           'if (finish()', 'type.array-length')
    output = run(executable, "--emit", "types", "--literal-code",
                 "type X { public u8 n; u8* op[]<type T>(self, T key) => &self.n; "
                 "u8!* op[]!(self!, usize key) => &self.n!; }")
    matches = [match[7] for match, _ in diagnostic_messages(output)]
    check(matches == ["type.index-signature"], output.stderr.decode())
    defaults = ('type X { public u8 n; u8* op[]<usize M := 1>(self, usize key) => &self.n; '
                'u8!* op[]!<usize N := 2>(self!, usize key) => &self.n!; }')
    expect_messages(executable, defaults, "types", False,
                    ('u8!* op[]!', 'error', 'type.index-signature'))
    verify(executable, defaults.replace('N := 2', 'N := 1'))
    verify(executable, comparison, stage="mir", shipped_std=True)
    verify(executable, repetition, 'R {}; 2', 'own.dup-disabled', shipped_std=True)


def check_array_branch_lengths(executable: Path) -> None:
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
                    selected = expression
                    good, wrong = right, bad
                    if before.startswith("bool"):
                        if left.startswith("["):
                            selected = selected.replace(left, f"{element}[2] {left}", 1)
                            good, wrong = f"{element}[2] {right}", f"{element}[3] {bad}"
                    verify(executable, prefix + selected.replace("{}", good) + after + " }", stage="mir")
                    changed_length = prefix + selected.replace("{}", wrong) + after + " }"
                    if before.startswith("bool") and left.startswith('"'):
                        verify(executable, changed_length, stage="mir")
                    else:
                        expect_messages(executable, changed_length, "types", False, (marker, "error", "type.branch-value"))
    nested = "void test(bool b) { u8[auto][auto] x = if (b) [[1], [2]] else "

    def check_nested(*, shipped_std: bool = False) -> None:
        output = run(executable, "--emit", "mir", "--literal-code", nested + "[[3], [4]]; }", shipped_std=shipped_std)
        check(output.returncode == 0 and b'"name":"x","type":"u8[1][2]"' in output.stdout
              and b"[auto]" not in output.stdout, output.stderr.decode() + output.stdout.decode())

    check_nested()
    expect_messages(executable, nested + "[[3, 4], [5, 6]]; }", "types", False,
                    ("if (b)", "error", "type.branch-value"))
    check_nested(shipped_std=True)
    expect_messages(executable, nested + "[[3, 4], [5, 6]]; }", "types", True,
                    ("if (b)", "error", "type.branch-value"))


def check_sequence_comparison_context(executable: Path) -> None:
    header = "bool same(u8[] v, u8[2] a, bool b, u8 k) => "
    bare = ("v|[]", "a|[1, 2]", "v|(if (b) v else [])", "v|(if (b) [1, 2] else [1, 3])",
            "a|(if (b) a else [1, 2])", "a|(match k { 0 => [1, 2]; else => a; })",
            "v|(match k { 0 => v; else => []; })")

    def reject_initializer(source: str, initializer: str, *, shipped_std: bool = False) -> None:
        offset = source.index("[", source.index("=> ") + 3)
        output = run(executable, "--emit", "types", "--literal-code", source, shipped_std=shipped_std)
        got = [(int(d[3]), d[7]) for d, _ in diagnostic_messages(output) if d[6] == "error"]
        expected = [(offset + 1, "type.initializer")]
        if "[1, 3]" in initializer:
            expected.append((source.index("[1, 3]") + 1, "type.initializer"))
        check(got == expected, output.stderr.decode())

    for op in ("==", "!="):
        for reverse in (False, True):
            for pair in bare:
                value, bad = pair.split("|")
                left, right = (bad, value) if reverse else (value, bad)
                reject_initializer(header + f"{left} {op} {right};", bad)
            for branch in ('(if (b) v else "ab")', '(match k { 0 => v; else => "ab"; })'):
                left, right = (branch, "v") if reverse else ("v", branch)
                verify(executable, header + f"{left} {op} {right};", stage="mir")
    for element in ("u8", "u16", "u32"):
        for token in ('"ab"', '(if (b) "ab" else "cd")', '(if (b) v else "ab")',
                      f'{element}[2] [1, 2]', f'{element}[] []',
                      f'(match k {{ 0 => {element}[] []; else => "cd"; }})'):
            source = f"bool same({element}[] v, {element}[2] a, bool b, u8 k) => v == {token};"
            verify(executable, source, stage="mir")
        verify(executable, f'bool same({element}[] v, {element}[2] a, bool b) => v == (if (b) a else "ab");',
               "if (b)", "type.branch-value")
    custom = 'type W { bool op==(self, u8[] v) => v.len() == 0; }\nbool same(W w) => w == [];'
    verify(executable, custom, stage="mir")
    initializer = "(if (b) [1, 2] else [1, 3])"
    reject_initializer(header + f"v == {initializer};", initializer, shipped_std=True)
    verify(executable, custom, stage="mir", shipped_std=True)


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
    verify(executable, key + f.replace("BODY", "if T == u8 { u8* p = &n; }"),
           stage="mir")
    for body, pack, valid in cases:
        source = key + f.replace("BODY", body) + f"void use(bool b) {{ f<{pack}>(b); }}"
        if valid:
            verify(executable, source, stage="mir")
        else:
            expect_messages(executable, source, "types", False, ("n> k", "error", "type.comptime-value"))
    earlier = ("void f<type... Ts>() { u8 n = 2; for type T in Ts { "
               "if T == u16 { Key<n> k {}; } else { auto p = &n; EXIT } } }\n")
    no_exit = key + earlier.replace("EXIT", "")
    for exit_statement, pack, valid in (("", "u16, u8", True), ("", "u8, u16", False),
                                         ("return;", "u8, u16", True), ("continue;", "u8, u16", False),
                                         ("break;", "u8, u16", True)):
        source = key + earlier.replace("EXIT", exit_statement) + f"void use() {{ f<{pack}>(); }}"
        if valid:
            verify(executable, source, stage="mir")
        else:
            expect_messages(executable, source, "types", False, ("n> k", "error", "type.comptime-value"))
    verify(executable, no_exit + "void use() { f<u16, u8>(); }", stage="mir", shipped_std=True)
    expect_messages(executable, no_exit + "void use() { f<u8, u16>(); }", "types", True,
                    ("n> k", "error", "type.comptime-value"))


def check_comptime_use_points(executable: Path) -> None:
    reflection = 'type Flag<u8 N> {}\nvoid f() { type A = Flag<(1..3).end>; }'
    label_exit = "void f(bool flag) { usize n = 2; 'exit: if true { auto p = &n; if flag { break 'exit; } return; } type A = u8[n]; }"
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
        reflection,
    )
    invalid = (
        'void f() { usize n = 2; auto p = &n; type A = u8[n]; }',
        'void f() { usize n = 2; for 0..2 { type A = u8[n]; auto p = &n; } }',
        'void f() { usize n = 2; for 0..2 { type A = u8[n]; if false { auto p = &n; } } }',
        'void f(bool flag) { usize n = 2; if flag { auto p = &n; } type A = u8[n]; }',
        'void f(bool flag) { usize n = 2; for 0..1 { auto p = &n; if flag { break; } return; } type A = u8[n]; }',
        label_exit,
    )

    def reject_array_length(source: str, *, shipped_std: bool = False) -> None:
        start = source.index("[n]") + 1
        output = run(executable, "--emit", "types", "--literal-code", source, shipped_std=shipped_std)
        matches = [(int(match[3]), match[7]) for match, _ in diagnostic_messages(output) if match[6] == "error"]
        check(matches == [(start + 1, "type.array-length")], output.stderr.decode())

    for source in valid:
        verify(executable, source, stage="mir")
    for source in invalid:
        reject_array_length(source)
    verify(executable, reflection, stage="mir", shipped_std=True)
    reject_array_length(label_exit, shipped_std=True)


def check_target_values(executable: Path) -> None:
    source = """type Platform { public #target:Os os; }
#target:Os k = #target:os;
#target:Os* addressOfUserGlobal() => &k;
#target:Os current() => #target:os;
#target:Os generic<type T>(T witness) => (#target:os);
void take(~#target:Os value) {}
void mutate(#target:Os! value) { value = Linux; }
void view(#target:Os value) {}
void probe() {
    auto inferred = #target:os;
    #target:Os explicit = #target:os;
    Platform platform {os = #target:os};
    take(#target:os);
    mutate((#target:os));
    view(#target:os);
    #target:os;
    (#target:os);
    generic<u8>(0);
}
bool comparison() => #target:os == Windows;
bool selection() => match #target:os { Windows => true; Linux => false; };
void conditional() if #target:os == Windows {}
usize targetSize() => #target:os:type:size;
auto tag = #target:os:enum:tag_of(#target:os);
type Selected<#target:Os Value> {}
Selected<#target:os> selected {};
if #target:os == Windows { u8 branch() => 1; }
else { #error("unexpected target"); }
"""
    for stage in ("types", "mir"):
        verify(executable, source, stage=stage)

    for value in ("#target:os", "(#target:os)"):
        verify(executable, f"void probe() {{ &{value}; }}", f"&{value}", "type.address-place")
        verify(executable, f"auto address = &{value};", f"&{value}", "type.address-place")
        verify(executable, f"type Address<#target:Os* P> {{}}\nAddress<&{value}> invalid {{}};",
               f"&{value}", "type.address-place")
        verify(executable, f"void probe() {{ {value} = Linux; }}", value, "type.assignment-place")
        verify(executable, f"void probe() {{ ~{value}; }}", f"~{value}", "type.void-place")
        duplicate = f"void probe() {{ dup {value}; }}"
        expect_messages(executable, duplicate, "types", False)
        expect_messages(executable, duplicate, "mir", False, ("dup", "warning", "own.redundant-dup"))

    verify(executable, "#target:Os k = #target:os;\nvoid probe() { k; }", "k;", "type.discarded-place")
    messages = run(executable, "--emit", "types", "--literal-code", "#error(#target:os);")
    check([(header[7], text) for header, text in diagnostic_messages(messages)] == [("type.compiler-error", "Windows")],
          messages.stderr.decode())


def check_compiler_diagnostics(executable: Path) -> None:
    reached = "`#error` was reached."
    silent = ('#error_if(false, Missing:type:size);\n#error_if(false, "");\n'
              'void test() { #error_if(false, Missing:type:size); #error_if(false, ""); }\n'
              'void uncalled<type T>() { #error(T, Missing:type:size); }\n'
              'void use<type T>() { if T == u16 { #error(T); } }\n'
              'void selected() { use<u8>(); }')
    source = ('enum Level { Low, High }\ntrait Mark {}\ntype Named {}\n'
              'void report<type... Ts>() {\n'
              '    #error("kinds: ", Named:type:name, ":", Mark, ":", Level:High, f":{2u8}:", ...Ts);\n'
              '}\nvoid use() { report<u8, u16>(); }\n#error();')
    errors = (('#error("kinds:', 'error', 'type.compiler-error'), ('#error();', 'error', 'type.compiler-error'))
    verify(executable, silent, stage="mir")
    expect_messages(executable, source, "mir", False, *errors)
    output = run(executable, "--emit", "types", "--literal-code", source)
    text = output.stderr.decode()
    chunks = [match[8] for match, _ in diagnostic_messages(output) if match[7] == "type.compiler-error"]
    check(len(chunks) == 2 and chunks.count(reached) == 1, text)
    message = next(chunk for chunk in chunks if chunk != reached)
    start = 0
    for piece in ("kinds: ", "Named", "Mark", "High", "2", "u8", "u16"):
        found = message.find(piece, start)
        check(found >= start, text)
        start = found + len(piece)
    check("In `report<u8, u16>`." in text and text.count("Instantiated here") == 1, text)
    for note in ("Message text", "Text piece", "Type piece", "Trait piece", "Primitive piece", "Enum piece"):
        check(note not in text, text)
    condition_text = "The condition `1 == 1` is true."
    cases = (
        ('#error()', reached),
        ('#error("")', reached),
        ('#error(...Empty:type:args)', reached),
        ('#error("  ")', "  "),
        ('#error_if(1 == 1)', condition_text),
        ('#error_if(1 == 1, "")', condition_text),
        ('#error_if(1 == 1, "", f"")', condition_text),
        ('#error_if(1 == 1, ...Empty:type:args)', condition_text),
        ('#error_if(1 == 1, " ", f" ")', "  "),
    )

    def check_messages(source: str, line: int, column: int, *wanted: str) -> None:
        result = run(executable, "--emit", "mir", "--literal-code", source)
        actual = [(int(header[2]), int(header[3]), header[6], header[7], text)
                  for header, text in diagnostic_messages(result)]
        expected = [(line, column, "error", "type.compiler-error", text) for text in wanted]
        check(result.returncode == 1 and actual == expected, (source, actual, expected))

    for directive, expected in cases:
        check_messages(f"type Empty {{}}\n{directive};", 2, 1, expected)
        check_messages(f"type Empty {{}}\nvoid probe() {{ {directive}; }}", 2, len("void probe() { ") + 1, expected)

    generic_head = "void report<type T, type... Ts>() { "
    check_messages(generic_head + "#error_if(1 == 1, ...Ts); }\nvoid use() { report<u8>(); report<u16>(); }",
                   1, len(generic_head) + 1, *(condition_text + f"\nIn `report<{kind}>`." for kind in ("u8", "u16")))
    expect_messages(executable, 'void bad(u8 n) { #error(f"fwa{n}"); }', "mir", False,
                    ('n}"', 'error', 'type.compiler-message'))
    expect_messages(executable, 'void bad(u8 n) { #error_if(true, "", f"{n}", ""); }', "mir", False,
                    ('n}"', 'error', 'type.compiler-message'))
    expect_messages(executable, 'void done() { return; #error("after return"); }', "types", False,
                    ('#error', 'warning', 'flow.unreachable'), ('#error', 'error', 'type.compiler-error'))
    verify(executable, silent, stage="mir", shipped_std=True)
    expect_messages(executable, source, "mir", True, *errors)


def check_generic_compile_time_errors(executable: Path) -> None:
    declared = 'type Key<u8 N> {}\nu8 c<u8 N> = N;\n'
    body = ('void bad<type T>(bool b, u8 n) {\n'
            '    #error_if(b); #error_if(3); #error_if();\n'
            '    type A = u8[n]; Key<n> k {}; u8 x = c<n>;\n'
            '}\n')
    calls = 'void use(bool b, u8 n) { bad<u8>(b, n); bad<u16>(b, n); }'
    for tail in ("", calls):
        text = declared + body + tail
        expect_messages(executable, text, "types", False,
                        ("b);", "error", "type.compiler-condition"),
                        ("3);", "error", "type.condition"),
                        ("();", "error", "type.compiler-condition"),
                        ("n];", "error", "type.array-length"),
                        ("n> k", "error", "type.comptime-value"),
                        ("n>;", "error", "type.comptime-value"))
        output = run(executable, "--emit", "types", "--literal-code", text)
        check("Instantiated here" not in output.stderr.decode(), output.stderr.decode())
    slow = ('void delayed<type T>(bool b, u8 n) {\n'
            '    if T == u16 { #error_if(b); Key<n> k {}; }\n'
            '    #error_if(T == u32);\n'
            '}\n'
            'void unused<type T>() { #error_if(true); }\n')
    verify(executable, declared + slow, stage="mir")
    skipped = declared + slow + 'void use(bool b, u8 n) { delayed<u8>(b, n); }'
    delayed_error = declared + slow + 'void use(bool b, u8 n) { delayed<u16>(b, n); }'
    selected_errors = (("b);", "error", "type.compiler-condition"), ("n> k", "error", "type.comptime-value"))
    verify(executable, skipped, stage="mir")
    expect_messages(executable, delayed_error, "types", False, *selected_errors)
    expect_messages(executable, declared + slow + 'void use(bool b, u8 n) { delayed<u32>(b, n); }',
                    "types", False, ("#error_if(T == u32)", "error", "type.compiler-error"))
    verify(executable, declared + 'void ok<type T>(T x) { type A = u8[x:type:size]; Key<2> k {}; u8 y = c<2>; } '
           'void use() { ok<u16>(4); }', stage="mir")
    verify(executable, 'u8 global = 0; type Address<u8* P> {} void f<type T>() { Address<&global> a {}; } '
           'void use() { f<u8>(); }', stage="mir")
    for condition in ("b && T == u8", "T == u8 && b"):
        source = f"void f<type T>(bool b) {{ #error_if({condition}); }}"
        for tail in ("", "void use(bool b) { f<u8>(b); f<u16>(b); }"):
            expect_messages(executable, source + tail, "types", False,
                            (condition, "error", "type.compiler-condition"))
    selected = "void f<type T>(bool b) { #error_if(if (T == u8) b else false); }"
    verify(executable, selected + "void use(bool b) { f<u16>(b); }", stage="mir")
    expect_messages(executable, selected + "void use(bool b) { f<u8>(b); }", "types", False,
                    ("if (T == u8)", "error", "type.compiler-condition"))
    verify(executable, skipped, stage="mir", shipped_std=True)
    expect_messages(executable, delayed_error, "types", True, *selected_errors)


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


def check_independent_type_errors(executable: Path) -> None:
    declarations = "type A { public u8 x; }\nu8 h(u8 n) => n;\n"
    parameters = "bool b, u8 x, u16 y, A a, u8[] v, u16[] w"
    arguments = "b, x, y, a, v, w"
    cases = (
        ("u8 s1 = y;", "type.mismatch"), ("u8! n = 0; n = y;", "type.mismatch"),
        ("auto s2 = h(y);", "type.mismatch"), ("auto s3 = h(x, x);", "type.argument-count"),
        ("auto s4 = a.zz;", "type.unknown-member"), ("auto s5 = *x;", "type.dereference"),
        ("auto s6 = [1, 2];", "type.initializer"), ("bool s7 = v == w;", "type.comparison"),
        ('auto s8 = if (b) "ab" else u8[2] [1, 2];', "type.branch-value"),
        ("if x {}", "type.condition"), ("return y;", "type.mismatch"),
    )
    for statement, code in cases:
        for method in (False, True):
            if method:
                shell = "type ReceiverGENERIC { public void bad(self, " + parameters + ") {\n"
                call = "Receiver<{}> obj{} {}; obj{}.bad(" + arguments + ");"
                use = [call.format(t, i, "{}", i) for i, t in enumerate(("u8", "u16"))]
            else:
                shell = "void badGENERIC(" + parameters + ") {\n"
                use = [f"bad<{t}>({arguments});" for t in ("u8", "u16")]
            tail = "\n}" + (" }" if method else "")
            template = declarations + shell + "    " + statement + tail
            ordinary = run(executable, "--emit", "types", "--literal-code", template.replace("GENERIC", ""))
            expected = [(d[2], d[3], d[7]) for d, _ in diagnostic_messages(ordinary) if d[6] == "error"]
            check(len(expected) == 1 and expected[0][2] == code, ordinary.stderr.decode())
            generic = template.replace("GENERIC", "<type T>")
            for picked in ([], use[:1], use, use[::-1]):
                source = generic
                if picked:
                    source += "\nvoid use(" + parameters + ") { " + " ".join(picked) + " }"
                output = run(executable, "--emit", "types", "--literal-code", source)
                actual = [(d[2], d[3], d[7]) for d, _ in diagnostic_messages(output) if d[6] == "error"]
                check(actual == expected and "Instantiated here" not in output.stderr.decode(),
                      source + "\n" + output.stderr.decode())

    dependent_bounds = ("void f<usize N>(bool b, u8[2] a, u8[N] c) { auto x = if (b) a else c; }\n"
                        "void use(bool b, u8[2] a) { f<2>(b, a, a); }")
    dependent_element = "void f<type T>(bool b, T[2] a, T[3] c) { T[auto] x = if (b) a else c; }"
    guarded = ("trait Marker {}\ntype A {}\ntrait Marker in A {}\n"
               "void f<type T>(u16 y) { if Marker in T { u8 x = y; } }\n"
               "void use(u16 y) { f<u8>(y); }")
    conditioned = ("type Owner<type T> { public void m(self, u16 y) if T == u8 { u8 x = y; } }\n"
                   "void use() { Owner<u16> blank = {}; }")
    for source in (dependent_bounds, dependent_element, guarded, conditioned):
        verify(executable, source, stage="mir")


def check_parametric_address_diagnostics(executable: Path) -> None:
    declarations = "u8 a = 1; u8 b = 1; "
    invalid = "bool same<u8* P> = P == &a; "
    use = "void f() { auto x = same<&a>; auto y = same<&b>; } "
    dependent = "bool same<type T, T P> = P == P; "
    for tail in (invalid, invalid + use, use + invalid):
        verify(executable, declarations + tail, "P == &a", "type.constant-initializer",
               stage="mir")
    verify(executable, 'u8[] text<type T> = T:type:name; u8[] name = text<u8>;', stage="mir")
    verify(executable, dependent, stage="mir")
    valid = dependent + "bool valid = same<u8, 1>;"
    mixed = declarations + dependent + "bool invalid = same<u8*, &a>; bool valid = same<u8, 1>;"
    verify(executable, valid, stage="mir")
    verify(executable, mixed, "P == P", "type.address-constant", stage="mir")
    verify(executable, valid, stage="mir", shipped_std=True)
    verify(executable, mixed, "P == P", "type.address-constant", stage="mir", shipped_std=True)


def check_independent_projections(executable: Path) -> None:
    nested_field = "type ItemARG { public u16 n; } type BoxARG { public ItemUSE x; public u8 f(self) =>\n self.x.n; }"
    cases = (
        ("type BoxARG { public u16 n; public u8 f(self) =>\n self.n; }", "self.n", "type.mismatch", "Box"),
        ("type BoxARG { public void f(self) {\n self.missing(); } }", "missing", "type.unknown-member", "Box"),
        (nested_field, "self.x.n", "type.mismatch", "Box"),
        ("type BoxARG { public u16 get(self) => 5; public u8 f(self) =>\n self.get(); }", "self.get()", "type.mismatch", "Box"),
        ("type ItemARG { public u16 n; } u8 fARG(ItemUSE p) =>\n p.n;", "p.n", "type.mismatch", "Item"),
        ("type ItemARG { public u16 n; } u8 fARG(ItemUSE[] p) =>\n p[0].n;", "p[0].n", "type.mismatch", "slice"),
        ("type ItemARG { public u16 n; } u8 fARG(ItemUSE p) { auto local = p.n;\n return local; }", "local;", "type.mismatch", "Item"),
        ("void fARG() {\n u8:foo n = 1; }", "foo", "resolve.type-member", "fn"),
        ("type Text { ~self {} } void fARG(Text t) {\n auto sum = t + t; }", "t + t", "type.binary-operator", "Text"),
        ("void fARG() {\n auto n = Nope:len; }", "Nope", "resolve.path-start", "fn"),
        ("u8 KARG =\n missing;", "missing", "type.unknown-name", "constant"),
        ("u8 KARG =\n 1u16;", "1u16", "type.mismatch", "constant"),
    )
    for template, marker, code, kind in cases:
        anchor = template.splitlines()[1].index(marker) + 1
        expected = [("2", str(anchor), code)]
        generic = template.replace("ARG", "<type T>").replace("USE", "<T>")
        ordinary = template.replace("ARG", "").replace("USE", "")
        def verify_source(source: str, *, shipped_std: bool = False) -> None:
            output = run(executable, "--emit", "types", "--literal-code", source, shipped_std=shipped_std)
            actual = [(m[2], m[3], m[7]) for m, _ in diagnostic_messages(output) if m[6] == "error"]
            check(output.returncode == 1 and actual == expected and b"Instantiated here" not in output.stderr,
                  source + "\n" + output.stderr.decode())

        verify_source(ordinary)
        for types in ((), ("u8",), ("u8", "u16"), ("u16", "u8")):
            source = generic
            for index, arg in enumerate(types):
                call = {
                    "Box": f"void use{index}(Box<{arg}> p) {{ p.f(); }}",
                    "Item": f"void use{index}(Item<{arg}> p) {{ f<{arg}>(p); }}",
                    "slice": f"void use{index}(Item<{arg}>[] p) {{ f<{arg}>(p); }}",
                    "Text": f"void use{index}(Text t) {{ f<{arg}>(t); }}",
                    "fn": f"void use{index}() {{ f<{arg}>(); }}",
                    "constant": f"u8 value{index} = K<{arg}>;",
                }
                source += "\n" + call[kind]
            verify_source(source)
        if template == nested_field:
            verify_source(source, shipped_std=True)

    for args in ((), ("",), ("u8",), ("u16", ""), ("", "u16")):
        template = "void f<type... Ts>(u16 y) { for type U in Ts { u8 s = y; } }"
        tail = "\nvoid use(u16 y) { " + " ".join(f"f<{arg}>(y);" for arg in args) + " }" if args else ""
        verify(executable, template + tail, "y;", "type.mismatch")
    choose = "u8 K<type T> = if (T == u8) 1 else 2u16;"
    verify(executable, choose)
    verify(executable, choose + " u8 valid = K<u8>;")
    verify(executable, choose + " u8 invalid = K<u16>;", "2u16", "type.mismatch")
    field = "type Box<type T> { public T value; public u8 f(self) => self.value; }"
    verify(executable, field)
    projected = field + " u8 use(Box<u8> b) => b.f();"
    verify(executable, projected)
    verify(executable, field + " u8 use(Box<u16> b) => b.f();", "self.value", "type.mismatch")
    loop = "void f<type... Ts>(u16 y) { for type U in Ts { if U == u8 { u8 s = y; } } }"
    verify(executable, loop + " void use(u16 y) { f<>(y); f<u16>(y); }")
    verify(executable, loop + " void use(u16 y) { f<u8>(y); }", "y;", "type.mismatch")
    verify(executable, projected, shipped_std=True)


def check_contextual_trial_paths(executable: Path) -> None:
    comparisons = (
        ("Color x", "x == Red", "Red == x"),
        ("u8*? x", "x == void", "void == x"),
        ("u16[] x", 'x == "é"', '"é" == x'),
        ("u8 x, bool flag", "x == (if (flag) 3 else 4)", "(if (flag) 3 else 4) == x"),
        ("u8 x, u8 k", "x == (match k { 0 => 3; else => 4; })", "(match k { 0 => 3; else => 4; }) == x"),
        ("Color x, bool flag", "x == (if (flag) Red else Blue)", "(if (flag) Red else Blue) == x"),
        ("u16[] x, u8 k", 'x == (match k { 0 => "😀"; else => "😎"; })', '(match k { 0 => "😀"; else => "😎"; }) == x'),
        ("u8 x, u8 y, bool flag", "x == (if (flag) y else 3)", "(if (flag) y else 3u8) == x"),
        ("u16[] x, u16[] y, bool flag", 'x == (if (flag) y else "😀")', '(if (flag) "😀" else y) == x'),
        ("Color x, Color y, bool flag", "x == (if (flag) y else Red)", "(if (flag) Red else y) == x"),
    )
    for generic in ("", "<type T>"):
        for params, direct, reverse in comparisons:
            verify(executable, f"enum Color {{ Red, Blue, dup = auto; }} bool f{generic}({params}) => {direct} && {reverse};", stage="mir")
        verify(executable, "u8 C = 3; usize select<u8... Ns>() => Ns:len; "
               f"usize f{generic}() => select<C + 1, (if (true) 2 else 3)>();", stage="mir")
        verify(executable, "void collect(u8[2]... values) {} "
               f"void f{generic}() {{ collect([1; if (true) 2 else 3]); }}", stage="mir")
        verify(executable, "void collect(u8[2]... values) {} "
               f"void f{generic}() {{ collect([1; 1 + 1]); }}", stage="mir")
        verify(executable, "type X { public u8 n; u16 op+(self, u8 n) => n; u8 op+(u8 n, self) => n; } "
               f"void f{generic}(X x) {{ u16 left = X:op+(x, 3); u8 right = X:op+(3, x); }}", stage="mir")
    verify(executable, "u16 C = 3; void select<u8... Ns>() {} void f() { select<C + 1>(); }",
           "C + 1", "type.argument-distribution")