from pathlib import Path
import re
from typing import cast

from stage_schema import records
from test_frontend import check, diagnostic_messages, diagnostics, run
from type_checks.completeness import expect_messages
from type_checks.dump import Dump


BRACE_HELP = "A branch with braces is never compile-time known. Write its value as an expression without braces."


def check_nested_break_values(executable: Path) -> None:
    prefix = "u8 f(bool c, bool d) { auto k = 'q: if (c) "
    operand = "(if (d) { break 'q true; } else 3u8)"
    for arm, marker in ((operand, operand), ("{ break " + operand + "; }", "break (if")):
        source = prefix + arm + " else 4u8; return 0; }"
        expect_messages(executable, source, "types", False, (marker, "error", "type.branch-value"))

    match = "match 1u8 { 1 { break (match 1u8 { 1 { break 'q 2; } else => 3; }); } else => 4; }"
    expect_messages(executable, "u8 f() { u8 k = 'q: " + match + "; return k; }", "mir", False)
    both_exit = "{ break (if (d) { break 'q 1; } else { break 'q 2; }); }"
    expect_messages(executable, prefix + both_exit + " else " + both_exit + "; return k; }", "mir", False)
    known_if = prefix.replace("if (c)", "if (true)") + both_exit + " else 4u8; return k; }"
    expect_messages(executable, known_if, "mir", False, ("4u8", "warning", "flow.unreachable"))

    for value, definitions in (("if (d) { return 1; } else { return 2; }", ""),
                               ("stop()", "^ stop() { for {} } ")):
        for arm in ("=> " + value + ";", "{ break (" + value + "); }"):
            selected = "match 1u8 { 1 " + arm + " else => 4u8; }"
            source = definitions + "u8 f(bool d) { auto k = " + selected + "; return 0; }"
            result = run(executable, "--emit", "types", "--literal-code", source)
            expected = [(source.index("return 0;") + 1, "warning", "flow.unreachable")]
            if definitions:
                expected.append((source.index("u8 f(") + 1, "warning", "flow.never-returns"))
            actual = [(int(item[3]), item[6], item[7]) for item, _ in diagnostic_messages(result)]
            check(result.returncode == 0 and actual == expected, result.stderr.decode())
            row, = records("types", result.stdout)
            file = cast(Dump, row)
            types = {item["id"]: item["spelling"] for item in file["types"]}
            begin = source.index(selected)
            branch_types = [types[item["type"]] for item in file["expressions"]
                            if (item["begin"], item["end"]) == (begin, begin + len(selected))]
            check(branch_types == ["^"], f"{source}: expected a non-returning match, got {branch_types}")


def check_selected_compiler_errors(executable: Path) -> None:
    branch = 'if (N == 0) { #error("N must not be 0."); } else N'
    for template in (
        "void f<usize N>() { type A = u8[$]; } void use() { f<0>(); }",
        "type W<usize N> {} void f<usize N>() { type A = W<($)>; } void use() { f<0>(); }",
        "void f<usize N>() { u8[4] a = [1; $]; } void use() { f<0>(); }",
        "type F<usize N> { u8[$] x; } type A = F<0>;",
        "usize pick<usize N> = $; type A = u8[pick<0>];",
        "usize pick<usize N> = 1 + ($); type A = u8[pick<0>];",
        "void f<usize N>() { type A = u8[if (true) { #error(\"N must not be 0.\"); } else 1]; } void use() { f<0>(); }",
        "type F<usize N> { public usize x = $; } void use() { F<0> a {}; }",
        "void f<usize N>(usize x := $) {} void use() { f<0>(); }",
    ):
        result = run(executable, "--emit", "mir", "--literal-code", template.replace("$", branch))
        errors = [(match[7], message.splitlines()[0]) for match, message in diagnostic_messages(result) if match[6] == "error"]
        check(errors == [("type.compiler-error", "N must not be 0.")], result.stderr.decode())

    source = ("^ stop() { for {} } void length<usize N>() { type A = u8[if (N == 0) { stop(); } else N]; } "
              "void use() { length<0>(); }")
    result = run(executable, "--emit", "mir", "--literal-code", source)
    errors = [(match, message) for match, message in diagnostic_messages(result) if match[6] == "error"]
    check(len(errors) == 1, result.stderr.decode())
    match, message = errors[0]
    check(match[7] == "type.array-length" and int(match[3]) == source.index("{ stop(); }") + 1
          and message.startswith("An array length must be known at compile time.") and BRACE_HELP in message,
          result.stderr.decode())


def check_value_if_blocks(executable: Path) -> None:
    definition = """type W<usize N> {}
usize pick<usize N> = if (N == 0) { break 1; } else N;
usize nested<usize N> = 1 + (if (N == 0) { break 1; } else N);
usize literal<usize N> = if (false) { break 1; } else N;
void length<usize N>() { type A = u8[if (N == 0) { break 1; } else N]; }
void argument<usize N>() { type A = W<(if (N == 0) { break 1; } else N)>; }
void binding<usize N>() { usize s = if (N == 0) { break 1; } else N; type A = u8[s]; }
void independent<usize N>() { usize s = if (1 > 3) { break 1; } else 4; type A = u8[s]; }
void signature<usize N>(u8[if (N == 0) { break 1; } else N] x) {}
type Field<usize N> { u8[if (N == 0) { break 1; } else N] x; }
void conditional<usize N>() if (if (N == 0) { break false; } else true) {}
"""
    calls = """void uses() {
    type A = u8[pick<4>];
    type B = u8[nested<4>];
    type C = u8[literal<0>];
    length<4>();
    argument<4>();
    binding<4>();
    independent<0>();
    signature<4>([0; 4]);
    type F = Field<4>;
    conditional<4>();
}"""
    good = run(executable, "--emit", "types", "--literal-code", definition + calls)
    check(not diagnostics(good), good.stderr.decode())
    bad = run(executable, "--emit", "types", "--literal-code",
              definition + calls.replace("<4>", "<0>").replace("[0; 4]", "[0]"))
    check(sorted((line, code) for _, line, _, _, _, code in diagnostics(bad)) == [
        (2, "type.constant-initializer"), (3, "type.constant-initializer"), (5, "type.array-length"),
        (6, "type.comptime-value"), (7, "type.array-length"), (9, "type.array-length"),
        (10, "type.array-length"), (22, "type.declaration-condition"),
    ], bad.stderr.decode())
    independent = 'usize pick<usize N> = if (N == 0) { #error("N must not be 0."); } else N; '
    good = run(executable, "--emit", "types", "--literal-code", independent + "u8[pick<4>] x = [0; 4];")
    check(not diagnostics(good), good.stderr.decode())
    bad = run(executable, "--emit", "types", "--literal-code", independent + "u8[pick<0>] x = [0; 4];")
    check([text for match, text in diagnostic_messages(bad) if match[6] == "error"] == ["N must not be 0."],
          bad.stderr.decode())
    skipped = "usize f<type T, usize N> = if (N == 0) { T x = 1; break 2; } else N; type R = u8[f<bool, 4>];"
    good = run(executable, "--emit", "types", "--literal-code", skipped)
    check(not diagnostics(good), good.stderr.decode())
    bad = run(executable, "--emit", "types", "--literal-code", skipped.replace("break 2;", "break +;"))
    check(any(code.startswith("parse.") for *_, code in diagnostics(bad)), bad.stderr.decode())


def check_value_if_diagnostics(executable: Path) -> None:
    block = "{ break 1; }"
    selected = f"if (true) {block} else 2"
    counter = "if (false) { break 1; } else runtime()"
    nested = f"if (true) ({selected}) else 3"
    cases = (
        (f"u8 x = {selected};", block, "type.global-initializer", True),
        (f"usize x<usize N> = if (N == 0) {block} else {{ break 2; }};", block, "type.constant-initializer", True),
        (f"usize x<usize N> = if (1 > 3) N else {block};", block, "type.constant-initializer", True),
        (f"usize x<usize N> = if (1 > 3) {block} else {{ break 2; }};", "{ break 2; }", "type.constant-initializer", True),
        (f"usize runtime() => 2; usize x<usize N> = if (N == 0) {block} else runtime();",
         f"if (N == 0) {block} else runtime()", "type.constant-initializer", False),
        (f"type R {{ public u8 x = {selected}; }}", block, "type.default-constant", True),
        (f"void f(u8 x := {selected}) {{}}", block, "type.default-constant", True),
        (f"type R = u8[{selected}];", block, "type.array-length", True),
        (f"void f<usize N>() {{ type R = u8[if (N == 0) {block} else {{ break 2; }}]; }}",
         block, "type.array-length", True),
        (f"type W<usize N> {{}} type R = W<({selected})>;", block, "type.comptime-value", True),
        ('void f() { #error_if(if (true) { break false; } else true, "message"); }',
         "{ break false; }", "type.compiler-condition", True),
        (f"u8[2] x = [1; {selected}];", block, "type.repeat-count", True),
        (f"enum R as u8 {{ A = {selected} }}", block, "type.enum-constant", True),
        (f"bool f(u8 x) => match x {{ ({selected}) => true; else => false; }};", block, "type.constant-pattern", True),
        ("void f() if (if (true) { break true; } else false) {}",
         "if (if (true) { break true; } else false)", "type.declaration-condition", True),
        (f"u8 x = {nested};", block, "type.global-initializer", True),
        (f"u8 x = 1 + ({selected});", f"1 + ({selected})", "type.global-initializer", False),
        (f"void f() {{ usize s = {selected}; type R = u8[s]; }}", "s];", "type.array-length", False),
        (f"u8 runtime() => 1; u8 x = {counter};", counter, "type.global-initializer", False),
    )
    for source, marked, code, help_expected in cases:
        result = run(executable, "--emit", "types", "--literal-code", source)
        errors = [(match, text) for match, text in diagnostic_messages(result) if match[6] == "error"]
        check(result.returncode == 1 and len(errors) == 1, result.stderr.decode())
        match, message = errors[0]
        check(match[7] == code and int(match[3]) == source.index(marked) + 1
              and (f"help: {BRACE_HELP}" in message) == help_expected, result.stderr.decode())
        if help_expected and marked.startswith("{"):
            tail = result.stderr.decode().split(match[0], 1)[1]
            underline = re.search(r"^ +\| +\^(~*)\r?$", tail, re.MULTILINE)
            check(underline is not None and len(underline[1]) + 1 == len(marked), result.stderr.decode())