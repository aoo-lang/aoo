import re
from pathlib import Path
from typing import cast

from stage_schema import records
from test_frontend import check, diagnostics, run
from test_modules import write
from type_checks.dump import Dump


def check_end_operator(executable: Path) -> None:
    only_len = "type View { public usize len(self) => 1; u8[] op[..](self, usize..usize r) => []; }\n"
    disabled = only_len.replace("public usize len(self) => 1;", "usize op..(self) if false => 1;")
    disabled_trait = only_len + """trait End { usize op..(self) if false; }
trait End in View { usize op..(self) => 1; }
"""
    ambiguous = only_len + """trait A { usize op..(self); }
trait B { usize op..(self); }
trait A in View { usize op..(self) => 1; }
trait B in View { usize op..(self) => 2; }
"""
    cases = (
        (only_len + "u8[] f(View a) => a[..];", "a[..]", "type.slice-end"),
        (only_len + "u8[] f(View a) => a[1..];", "a[1..]", "type.slice-end"),
        (disabled + "u8[] f(View a) => a[..];", "a[..]", "type.slice-end"),
        (disabled_trait + "u8[] f(View a) => a[..];", "a[..]", "type.slice-end"),
        (ambiguous + "u8[] f(View a) => a[..];", "a[..]", "type.ambiguous-operator"),
        ("u8[] f(u8* a) => a[..];", "a[..]", "type.slice-end"),
        ("type A { u8 op..(self) => 0; }", "op..", "type.end-signature"),
        ("type A { usize op..(self, usize lo) => 0; }", "op..", "type.end-signature"),
        ("type A { usize op..(usize lo) => 0; }", "op..", "type.end-signature"),
        ("type A { usize op..<usize N>(self) => N; }", "op..", "type.end-signature"),
        ("type A { usize op..(self!) => 0; }", "!", "parse.operator-mutability"),
        ("type A { usize op..(~self) => 0; }", "~", "parse.operator-transfer"),
        ("trait A { usize op..(usize lo); }", "op..", "type.end-signature"),
        ("enum A { Item u8 op..(self) => 0; }", "op..", "type.end-signature"),
        ("type A { usize op..=(self) => 0; }", "..=", "parse.operator-name"),
        ("type A {} usize f(A a) => A:op..=(a);", "..=", "parse.operator-name"),
    )
    for source, marker, code in cases:
        result = run(executable, "--emit", "types", "--literal-code", source)
        begin = source.index(marker)
        line = source.count("\n", 0, begin) + 1
        column = begin - source.rfind("\n", 0, begin)
        check([(row[1], row[2], row[-1]) for row in diagnostics(result)] == [(line, column, code)],
              result.stderr.decode())


def check_contextual_operators(executable: Path) -> None:
    setup = (
        "enum C { Red, Blue(i32) } type Data { public i32 n; } "
        "type Bytes { u8!* data; "
        "u8[] op[..](self, usize..usize r) => self.data[r.start..r.end]; "
        "u8![] op[..]!(self!, usize..usize r) => self.data[r.start..r.end]; } "
        "V pick<type V>(i32 x) => x as V; V pickd<type V := i32>(i32 x) => x as V; "
    )
    parameters = (("+", "C"), ("/", "u8[]"), ("-", "u8![]"), ("&", "i64"), ("*", "Data"), ("|", "Data*?"), ("^", "i32[2]"))
    operands = (
        ("+", "Red"), ("+", "Blue(1)"), ("+", "(if (q) Red else Blue(1))"),
        ("/", '"ab"'), ("/", '(if (q) "ab" else "cd")'), ("-", "x[0..2]"),
        ("&", "pick(3)"), ("&", "pickd(3)"), ("&", "(if (q) 1 else 2)"),
        ("&", "(if (q) 1i64 else 2)"), ("&", "(match key { 0 => 1; else => 2; })"),
        ("&", "3"), ("*", "{n = 1}"), ("|", "void"), ("^", "[1, 2]"),
    )
    for forms in ((0,), (1,), (0, 1)):
        def methods(generic: bool = False) -> str:
            signatures: list[str] = []
            for op, parameter in parameters:
                if generic and op == "+":
                    parameter = "U"
                for receiver in forms:
                    args = f"self, {parameter} other" if receiver == 0 else f"{parameter} other, self"
                    signatures.append(f"i32 op{op}({args})")
            return "".join(item + (" => 1; " if generic else "; ") for item in signatures)

        declarations = methods()
        bodies = declarations.replace(";", " => 1;")
        trait = f"trait S {{ {declarations} }} "
        for flavour, definitions in (
            ("paths", trait + f"type N {{ i32 data; {bodies} trait S {{ {bodies} }} }} "),
            ("own", f"type N {{ i32 data; {bodies} }} "),
            ("trait", trait + f"type N {{ i32 data; trait S {{ {bodies} }} }} "),
            ("generic", f"type Box<type U> {{ i32 data; {methods(True)} }} type N = Box<C>; "),
        ):
            expressions: list[str] = []
            for op, operand in operands:
                for receiver in forms:
                    left, right = ("n", operand) if receiver == 0 else (operand, "n")
                    if flavour == "paths":
                        expressions.extend(f"{path}:op{op}({left}, {right});" for path in ("S", "(S in N)", "N"))
                    else:
                        if receiver == 1 and op in ("*", "^"):
                            left = f"({left})"
                        expressions.append(f"({left} {op} {right});")
            source = setup + definitions + "void use(N n, bool q, Bytes! x, u8 key) { " + " ".join(expressions) + " }"
            result = run(executable, "--emit", "mir", "--literal-code", source)
            check(result.returncode == 0 and not result.stderr, f"{flavour} {forms}: {result.stderr.decode()}")

            for path in ("(S in N)", "N") if flavour == "paths" else ("",):
                receiver = forms[0]
                for operand, kind in (("true", "type.mismatch" if path else "type.binary-operator"), ("Green", "type.unknown-name")):
                    left, right = ("n", operand) if receiver == 0 else (operand, "n")
                    call = f"{path}:op+({left}, {right})" if path else f"{left} + {right}"
                    prefix = setup + definitions + "void bad(N n) { "
                    result = run(executable, "--emit", "types", "--literal-code", prefix + call + "; }")
                    errors = [(column, code) for _, _, column, _, _, code in diagnostics(result)]
                    expected = len(prefix) + (call.index(operand) if kind != "type.binary-operator" else 0) + 1
                    check(errors == [(expected, kind)], f"{flavour} {forms} {call}: {result.stderr.decode()}")

                branch = "(if (missingCondition) Red else Blue(1))"
                left, right = ("n", branch) if receiver == 0 else (branch, "n")
                call = f"{path}:op+({left}, {right})" if path else f"{left} + {right}"
                source = setup + definitions + f"void badBranch(N n) {{ {call}; }}"
                result = run(executable, "--emit", "types", "--literal-code", source)
                errors = [(column, code) for _, _, column, _, _, code in diagnostics(result)]
                check(errors == [(source.index("missingCondition") + 1, "type.unknown-name")],
                      f"{flavour} {forms} {call}: {result.stderr.decode()}")

            if flavour != "paths":
                for receiver in forms:
                    for op, operand, spelling in (("&", "k", b"`i32`"), ("/", "s", b"`u8![]`")):
                        left, right = ("n", operand) if receiver == 0 else (operand, "n")
                        source = setup + definitions + f"void bad(N n, i32 k, u8![] s) {{ {left} {op} {right}; }}"
                        result = run(executable, "--emit", "types", "--literal-code", source)
                        check([d[-1] for d in diagnostics(result)] == ["type.binary-operator"] and spelling in result.stderr,
                              f"{flavour} {forms}: {result.stderr.decode()}")

    extra = setup + (
        "type Change { Change op+(self, C shade) => {}; Change op/(self, u8[] text) => {}; "
        "bool op==(self, C shade) => true; bool op<(self, C shade) => true; bool op>(self, u8[] text) => true; } "
        "void use(Change! m) { m += Red; m /= \"ab\"; m == Red; m < Red; m > \"ab\"; } "
        "Change folded<type... Ts>(Ts... values) => ...+(values); Change runFold(Change m) => folded(m, C:Red); "
    )
    extra += "i32 builtin(i32 a, i32 b, i32* p) { auto q = p + 1; return (a + b * 2) + ((q - p) as i32); }"
    result = run(executable, "--emit", "mir", "--literal-code", extra)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    result = run(executable, "--emit", "types", "--literal-code", setup + "void bad() { Red + Red; }")
    check(result.returncode == 1 and {d[-1] for d in diagnostics(result)} == {"type.unknown-name"}, result.stderr.decode())


def check_operator_operand_diagnostics(executable: Path) -> None:
    setup = (
        "enum C { Red, Blue(i32) } type Q { public i32 n; } "
        "type M { public i32 n; "
        "M op-(self, Q v) => {n = v.n}; i32 op*(self, Q v) => 1; i32 op*(Q v, self) => 1; "
        "i32 op&(self, i64 v) => 1; i32 op|(self, i8 v) => 1; "
        "i32 op^(self, i32[2] v) => 1; i32 op+(self, C v) => 1; "
        "public i32 field(self, Q v) => 1; public i32 number(self, i64 v) => 1; public i32 small(self, i8 v) => 1; "
        "public i32 array(self, i32[2] v) => 1; public i32 color(self, C v) => 1; } "
    )
    prefix = setup + "void bad(M! m, i32 k) { "

    def sole_error(source: str, kind: str) -> int:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", source)
        issues = diagnostics(result)
        check([(line, code) for _, line, _, _, _, code in issues] == [(1, kind)], f"{source}: {result.stderr.decode()}")
        return issues[0][2]

    contextual = (
        ("m - @", "{x = 1}", "field", "type.initializer-field"),
        ("(@) * m", "{x = 1}", "field", "type.initializer-field"),
        ("m * @", "{x = 1}", "field", "type.initializer-field"),
        ("m - @", "{}", "field", "type.missing-field"),
        ("m - @", "{n = true}", "field", "type.mismatch"),
        ("m - @", "{n = nope}", "field", "type.unknown-name"),
        ("m ^ @", "[nope, 2]", "array", "type.unknown-name"),
        ("m - @", "{n = 1, n = 2}", "field", "type.duplicate-field"),
        ("m ^ @", "[1]", "array", "type.initializer-count"),
        ("m ^ @", "[1, 2, 3]", "array", "type.initializer-count"),
        ("m & @", "{n = 1}", "number", "type.initializer"),
        ("m & @", "[1, 2]", "number", "type.initializer"),
        ("m + @", "{n = 1}", "color", "type.enum-initializer"),
        ("m + @", "[1]", "color", "type.enum-initializer"),
        ("m & @", "void", "number", "type.null-context"),
        ("m + @", "void", "color", "type.null-context"),
        ("m | @", "300", "small", "type.literal-range"),
        ("m | @", "1.5", "small", "type.literal-type"),
        ("m + @", "5", "color", "type.literal-type"),
        ("m + @", "Blue", "color", "type.variant-payload"),
        ("m + @", "Red(1)", "color", "type.variant-payload"),
        ("m + @", "Blue(true)", "color", "type.mismatch"),
        ("m + @", "Green", "color", "type.unknown-name"),
        ("m -= @", "{x = 1}", "field", "type.initializer-field"),
    )
    for operator, operand, method, kind in contextual:
        call = f"m.{method}({operand})"
        expression = operator.replace("@", operand)
        expected = sole_error(prefix + call + "; }", kind) - call.index(operand)
        column = sole_error(prefix + expression + "; }", kind) - operator.index("@")
        check(column == expected, f"{expression}: expected operand column {expected}, got {column}")

    for expression in ("({x = 1}) - m", "void + m", "k + {n = 1}", "k + [1]", "k + void",
                       "({n = 1}) + {n = 2}", "void + void", "m & k"):
        column = sole_error(prefix + expression + "; }", "type.binary-operator")
        check(column == len(prefix) + 1, f"{expression}: diagnostic at column {column}")
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", prefix + "m & k; }")
    check(b"`M`" in result.stderr and b"`i32`" in result.stderr, result.stderr.decode())
    for expr in ("m + nope", "k + Red", "Red + Red"):
        errors = [i for i in range(len(expr)) if expr.startswith("nope", i) or expr.startswith("Red", i)]
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", prefix + expr + "; }")
        check([(col, kind) for _, _, col, _, _, kind in diagnostics(result)]
              == [(len(prefix) + i + 1, "type.unknown-name") for i in errors], result.stderr.decode())

    for source in (
        setup + "M bad<type V>(V m) => m - {x = 1}; M call(M m) => bad(m);",
        setup + "M folded<type... Ts>(Ts... xs) => ...-(if (type(xs) == M) xs else ({x = 1})); "
                "M call(M m, i32 n) => folded(m, n);",
        "type Q { public i32 n; } trait Sub { i32 op-(self, Q v); } "
        "type M { trait Sub { i32 op-(self, Q v) => 1; } } i32 bad(M m) => m - {x = 1};",
    ):
        column = sole_error(source, "type.initializer-field")
        check(column == source.rindex("x = 1") + 1, f"initializer field at column {column}: {source}")


def check_builtin_operator_lookup(executable: Path) -> None:
    header = (
        "type Coupon { public i32 amount; } trait Mixed { "
        "i32 op+(self, u8 n); i32 op+(u8 n, self); i32 op-(self, i32* p); "
        "i32 op*(i32* p, self); i32 op<<(self, i32 n); i32 op<<(u8 n, self); "
        "i32 op&(self, f32 n); i32 op&(f32 n, self); bool op<(self, Coupon c); bool op>(self, u8 n); bool op==(self, Coupon c); } "
        "trait Mixed in i32 { "
        "i32 op+(self, u8 n) => 1; i32 op+(u8 n, self) => 2; i32 op-(self, i32* p) => 3; "
        "i32 op*(i32* p, self) => 4; i32 op<<(self, i32 n) => 5; i32 op<<(u8 n, self) => 6; "
        "i32 op&(self, f32 n) => 7; i32 op&(f32 n, self) => 8; bool op<(self, Coupon c) => true; bool op>(self, u8 n) => true; "
        "bool op==(self, Coupon c) => true; } "
    )
    program = header + (
        "void checked(i32 k, u8 u, f32 f, Coupon c, i32* p, i32* q) { "
        "k + u; u + k; k - p; (p * k); k << k; u << k; k & f; f & k; k > u; u < k; "
        "k < c; c > k; k <= c; c >= k; k == c; c == k; k != c; c != k; "
        "i32* l = p + k, r = k + p, s = p - k; isize d = p - q; bool same = p == q; "
        "i32 shift = k << u; u8 wide = u << 1; }"
    )
    same = (
        "trait Same { u8 op+(self, i32 r); } trait Same in i32 { u8 op+(self, i32 r) => 1; } "
        "i32 sum(i32 k) => (k + k) + (k + 1);"
    )
    unsized = (
        "trait Offset { i32 op+(self, void* p); i32 op+(void* p, self); } "
        "trait Offset in i32 { i32 op+(self, void* p) => 1; i32 op+(void* p, self) => 2; } "
        "i32 left(i32 k, void* p) => k + p; i32 right(i32 k, void* p) => p + k;"
    )
    oversized_literal = (
        "trait Large { bool op<(self, u16 r); } trait Large in u8 { bool op<(self, u16 r) => true; } "
        "bool left(u8 k) => k < 300; bool right(u8 k) => 300 > k;"
    )
    for source in (program, same, unsized, oversized_literal):
        result = run(executable, "--emit", "mir", "--no-std", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    for source, kind in (
        ("void bad(i32 k, u8 u) { k + u; }", "type.mismatch"),
        ("void bad(i32 k) { k << k; }", "type.literal-shift"),
        ("void bad(i32 k, f32 f) { k & f; }", "type.literal-integer"),
        (header + "trait More { i32 op+(self, u8 n); } trait More in i32 { i32 op+(self, u8 n) => 9; } "
         "void bad(i32 k, u8 u) { k + u; }", "type.ambiguous-operator"),
        (header + "trait More { bool op<(self, Coupon c); } trait More in i32 { bool op<(self, Coupon c) => false; } "
         "void bad(i32 k, Coupon c) { c > k; }", "type.ambiguous-operator"),
        ("type X { i32 op+(self, i32 n) => 1; } trait Plus { i32 op+(self, u8 n); } "
         "trait Plus in X { i32 op+(self, u8 n) => 2; } void bad(X x, u8 u) { x + u; }",
         "type.binary-operator"),
    ):
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", source)
        check([d[-1] for d in diagnostics(result)] == [kind], result.stderr.decode())


def check_nested_operators(executable: Path) -> None:
    common = "N gen<type T>(T value) => {n = 1}; "
    for both in (False, True):
        requirements = "type(self) op+(self, i32 r); type(self) m(self); "
        operators = "N op+(self, i32 r) => {n = r}; "
        if both:
            requirements += "type(self) op+(i32 l, self); "
            operators += "N op+(i32 l, self) => {n = l}; "
        setup = (f"trait S {{ {requirements} }} type N {{ public i32 n; {operators} public N own(self) => {{n = self.n}}; "
                 f"public i32 i(self) => self.n; trait S {{ {operators} N m(self) => {{n = self.n}}; }} }} ") + common
        for path in ("S", "(S in N)", "N"):
            bodies: list[str] = []
            for index, wrapper in enumerate(("S:m(@)", "(@).own()", "gen(@)", "if (q) @ else n.own()",
                                             "match key { 0 => @; else => n.own(); }")):
                expression = "n.own()"
                for _ in range(40):
                    expression = f"{path}:op+({wrapper.replace('@', expression)}, 1)"
                bodies.append(f"N nested{index}(N n, bool q, u8 key) => {expression}; ")
            result = run(executable, "--emit", "mir", "--literal-code", setup + "".join(bodies))
            check(result.returncode == 0 and not result.stderr, f"{path}, both forms {both}: {result.stderr.decode()}")
        if both:
            for pattern in ("(@).own() + 1", "gen(@) + 1", "(if (q) @ else n.own()) + 1", "n.own() + (@).i()"):
                expression = "n.own()"
                for _ in range(40):
                    expression = pattern.replace("@", expression)
                result = run(executable, "--emit", "mir", "--literal-code", setup + f"N nested(N n, bool q) => {expression};")
                check(result.returncode == 0 and not result.stderr, f"{pattern}: {result.stderr.decode()}")


def check_nested_contextual_operators(executable: Path) -> None:
    for both in (False, True):
        forms = "A op&(self, i32 r) => {n = r}; "
        if both:
            forms += "A op&(i32 l, self) => {n = l}; A op*(self, i32 r) => {n = r}; A op*(i32 l, self) => {n = l}; "
        setup = ("type A { public i32 n; public A own(self) => {n = self.n}; public i32 i(self) => self.n; "
                 "A op|(self, i32 r) => {n = r}; " + forms + "} type T = A; ")
        operations = ("a.own() & @", "A:op&(a.own(), @)", "T:op*(a.own(), @)", "A:op|(a.own(), @)") if both else ("a.own() & @",)
        for operation in operations:
            for branch in ("(if (q) (#).i() else 2)", "(match key { 0 => (#).i(); else => 2; })",
                           "(if (q) { break (#).i(); } else 2)"):
                expression = "a.own()"
                for _ in range(40):
                    expression = operation.replace("@", branch.replace("#", expression))
                source = setup + f"A nested(A a, bool q, u8 key) => {expression};"
                result = run(executable, "--emit", "mir", "--no-std", "--literal-code", source)
                check(result.returncode == 0 and not result.stderr, f"{both}, {operation}, {branch}: {result.stderr.decode()}")


def check_contextual_comparisons(executable: Path) -> None:
    cases = (
        ("i64", "<", ("if (b) 1 else 2", "match k { 1 => 1; else => 2; }", "if (b) 1i64 else 2")),
        ("u8[]", ">", ('if (b) "ab" else "cd"',)),
        ("C", "==", ("if (b) Red else Blue(1)", "match k { 1 => Red; else => Blue(1); }",
                      "if (b) { break Red; } else Blue(1)")),
    )
    for parameter, operation, operands in cases:
        operators = ("==",) if operation == "==" else (operation, "==")
        declarations = " ".join(f"bool op{op}(self, {parameter} v);" for op in operators)
        defaults = " ".join(f"bool op{op}(self, {parameter} v) => true;" for op in operators)
        parts: list[str] = []
        for operand in operands:
            for op in (("==", "!=") if operation == "==" else (operation, operation + "=")):
                reverse = op.replace("<", ">") if "<" in op else op.replace(">", "<")
                pair = (f"m {op} ({operand});", f"({operand}) {reverse} m;")
                parts.extend(pair)
        expressions = " ".join(parts)
        for owner, definition in (
            ("M", f"type M {{ {defaults} }}"),
            ("M", f"type M {{}} trait Compare {{ {declarations} }} trait Compare in M {{ {defaults} }}"),
            ("i32", f"trait Compare {{ {declarations} }} trait Compare in i32 {{ {defaults} }}"),
        ):
            source = f"enum C {{ Red, Blue(i32) }} {definition} void probe({owner} m, i32 k, bool b) {{ {expressions} }}"
            result = run(executable, "--no-std", "--emit", "mir", "--literal-code", source)
            check(result.returncode == 0 and not result.stderr, result.stderr.decode())
            source = (f"enum C {{ Red, Blue(i32) }} {definition} void generic<type T>(T m, i32 k, bool b) {{ {expressions} }} "
                      f"void probe({owner} m, i32 k, bool b) {{ generic(m, k, b); }}")
            result = run(executable, "--no-std", "--emit", "mir", "--literal-code", source)
            # The operator, and so the expected enum, depends on `T`. Short variant names are ordinary names there.
            body = source.index("void generic")
            names = [(1, body + match.start() + 1, "type.unknown-name")
                     for match in re.finditer(r"\b(?:Red|Blue)\b", source[body:])] if parameter == "C" else []
            check([(line, col, code) for _, line, col, _, _, code in diagnostics(result)] == names, result.stderr.decode())
            check(bool(names) or not result.stderr, result.stderr.decode())

    prefix = ("enum C { Red, Blue(i32) } type M { bool op==(self, C v) => true; bool op<(self, i64 v) => true; "
              "public bool equal(self, C v) => true; public bool less(self, i64 v) => true; } "
              "bool f(M m, bool b) => ")
    for expression, method, arm, marker, kind in (
        ("m == (@)", "equal", "if (b) Red else Green", "Green", "type.unknown-name"),
        ("(@) != m", "equal", "match key { 1 => Red; else => Green; }", "Green", "type.unknown-name"),
        ("m < (@)", "less", "if (b) 1 else true", "true", "type.mismatch"),
        ("(@) > m", "less", "if (b) { break 1; } else true", "true", "type.mismatch"),
    ):
        setup = prefix.replace("bool b)", "bool b, i32 key)")
        for call in (expression.replace("@", arm), f"m.{method}({arm})"):
            result = run(executable, "--no-std", "--emit", "types", "--literal-code", setup + call + ";")
            check([(line, col, code) for _, line, col, _, _, code in diagnostics(result)]
                  == [(1, len(setup) + call.rindex(marker) + 1, kind)], result.stderr.decode())

    for builtin in (
        "bool f(u16 k, bool b) => k <= (if (b) 1 else 2) && (match k { 0 => 1; else => 2; }) >= k;",
        "bool f(i32 k, bool b) => k == (if (b) 1 else 2);",
        "enum C { Red, Blue } bool f(C c, bool b) => c == (if (b) Red else C:Blue);",
    ):
        result = run(executable, "--no-std", "--emit", "mir", "--literal-code", builtin)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    for source, kind in (
        ("type A { bool op<(self, B b) => true; } type B { bool op>(self, A a) => true; } "
         "bool f(A a, B b) => a < b;", "type.ambiguous-operator"),
        ("type M { bool op<(self, i64 r) => true; bool op==(self, u64 r) => true; } "
         "bool f(M m, bool b) => m <= (if (b) 1 else 2);", "type.comparison"),
        ("type M { bool op<(self, i64 r) => true; } bool f(M m, i32 n) => m < n;", "type.comparison"),
    ):
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", source)
        check([code for _, _, _, _, _, code in diagnostics(result)] == [kind], result.stderr.decode())


def check_comparison_trial_isolation(executable: Path) -> None:
    operators = (
        "type A { bool op==<type T := u8[7]>(self, i32 v) => false; } "
        "type B { bool op==<type T := u16[3]>(self, A v) => true; } "
    )
    # Both conditions reject A before choosing B. Pack argument
    # distribution checks each contextual array in a surrounding trial.
    cases = (
        (False, "type Outer { bool op==(self, u8 v) => true; } "
                "bool probe(A a, B b, Outer outer) => "
                "outer == (if (a == b) 1 else 2) && outer == (if (a != b) 3 else 4);"),
        (True, "void pack(bool[1]... values) {} "
               "void probe(A a, B b) { pack([a == b], [a != b]); }"),
    )
    for packed, program in cases:
        source = operators + program
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
        dump = cast(Dump, next(iter(records("types", result.stdout))))
        types = {entry["id"]: entry["spelling"] for entry in dump["types"]}
        check("u8[7]" not in types.values(), "rejected candidate's default escaped its trial")
        instances = dump["instances"]
        check(len(instances) == (2 if packed else 1), f"unexpected committed instances: {instances}")
        by_signature = {types[item["signature"]]: item for item in instances}
        comparison = by_signature["[]bool(B, A)"]
        check([types[arg] for arg in comparison["arguments"]] == ["B", "u16[3]"], str(comparison))
        probe = source.index(" probe(")
        expressions = {
            source[item["begin"]:item["end"]]: item for item in dump["expressions"] if item["begin"] >= probe
        }
        for written in ("a == b", "a != b"):
            expression = expressions[written]
            check(expression.get("instance") == comparison["id"] and types[expression["type"]] == "bool", str(expression))
        if packed:
            pack = by_signature["[]void(bool[1], bool[1])"]
            call = expressions["pack([a == b], [a != b])"]
            check(call.get("instance") == pack["id"] and types[call["type"]] == "void", str(call))
            check(pack.get("runtimePacks") == [{"slot": 0, "start": 0, "length": 2}], str(pack))
        else:
            for literal in ("1", "2", "3", "4"):
                expression = expressions[literal]
                check(types[expression["type"]] == "u8", str(expression))


def check_character_comparisons(executable: Path) -> None:
    cases = (("u8", r"'\x80'"), ("u16", r"'\u{4e2d}'"), ("u32", "'😀'"))
    comparisons = [
        (encoding, expression)
        for encoding, literal in cases
        for op in ("==", "!=", "<", "<=", ">", ">=")
        for expression in (f"x {op} ({literal})", f"({literal}) {op} x")
    ]
    functions = [f"bool p{i}({encoding} x) => {expression};" for i, (encoding, expression) in enumerate(comparisons)]
    conversions = r"bool folded = (10 as u8) == '\n'; bool wide = '中' <= (20013 as u16);"
    overload = "type Glyph { bool op==(self, u16 v) => true; } bool equal(Glyph x) => '中' == x;"
    source = "\n".join([*functions, conversions, overload])
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    dump = cast(Dump, next(iter(records("types", result.stdout))))
    spelling = {entry["id"]: entry["spelling"] for entry in dump["types"]}
    encoded = source.encode()
    expressions = [(encoded[item["begin"]:item["end"]].decode(), item) for item in dump["expressions"]]
    for encoding, literal in cases:
        types = [spelling[item["type"]] for written, item in expressions if written == literal]
        check(types == [encoding] * 12, (literal, types))
    for written in (r"(10 as u8) == '\n'", "'中' <= (20013 as u16)"):
        check(any(text == written and item.get("constantBits") == "0x1" for text, item in expressions), written)
    check(any(text == "'中' == x" and item.get("target") is not None for text, item in expressions),
          "the named comparison did not select its overload")

    for source, literal, kind in (
        ("bool f(u8 x) => x < '中';", "'中'", "type.literal-encoding"),
        ("bool f(u16 x) => '😀' >= x;", "'😀'", "type.literal-encoding"),
        (r"bool f(u16 x) => x == '\x41';", r"'\x41'", "type.literal-encoding"),
        (r"bool f(u8 x) => '\u{d800}' == x;", r"\u{d800}", "lex.unicode-scalar"),
    ):
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(result.returncode == 1 and [(line, column, code) for _, line, column, _, _, code in diagnostics(result)]
              == [(1, source.index(literal) + 1, kind)], result.stderr.decode())


def check_missing_operand_context(executable: Path) -> None:
    nullable = "void f(bool b, i32 k, i32*? u, i32* p) { "
    comparisons = ("({n = 1}) == {n = 2}", "({n = 1}) < {n = 2}", "void == void", "void <= void",
                   "void != void", "void > void", "void >= void", "[1] == [1]", "void < 1", "({n = 1}) == 1")
    cases = [(nullable, f"auto a = {expr};", expr, "type.comparison") for expr in comparisons]
    for op in ("+", "-", "*", "/", "%", "<<", ">>", "&", "^", "|"):
        expr = f"(void) {op} (void)"
        cases.append((nullable, f"auto a = {expr};", expr, "type.binary-operator"))
    for expression in (
        "-void", "+void", "!void", "*void", "&void", "~void", "void++", "void--", "void!", "void??", "void && true",
        "b && void", "void as i32", "void.x", "void->x", "void[0]", "void(1)", "in void", "void..void",
        "if (b) void else void", "u == (if (b) void else p)", "k == void",
    ):
        cases.append((nullable, f"auto a = {expression};", "void", "type.null-context"))
    for expression, operand in (
        ("-{n = 1}", "{n = 1}"), ("!{n = 1}", "{n = 1}"), ("-[1]", "[1]"),
        ("({n = 1}) && true", "{n = 1}"), ("true || {n = 1}", "{n = 1}"), ("if ({n = 1}) 1 else 2", "{n = 1}"),
        ("({n = 1}) as i32", "{n = 1}"), ("({n = 1}).n", "{n = 1}"), ("({n = 1})[0]", "{n = 1}"), ("([1])[0]", "[1]"),
    ):
        cases.append((nullable, f"auto a = {expression};", operand, "type.initializer"))
    cases.extend((
        (nullable, "if void {}", "void", "type.null-context"),
        (nullable, "for i32 i in void {}", "void", "type.null-context"),
        (nullable, "void;", "void", "type.null-context"),
        (nullable, "[1];", "[1]", "type.initializer"),
        (nullable, "auto a = void + void;", "void + void", "type.binary-operator"),
        (nullable, "auto a = void;", "void", "type.null-context"),
        (nullable, "auto a = {n = 1};", "{n = 1}", "type.initializer"),
        (nullable, "auto a = dup void;", "void", "type.null-context"),
        ("void g<type T>(T x) { ", "auto a = -{n = 1};", "{n = 1}", "type.initializer"),
        ("void g<type T>(T x) { ", "auto a = void == void;", "void == void", "type.comparison"),
        ("void g<type T>(T x) { ", "auto a = 1 + {n = 1};", "1 + {n = 1}", "type.binary-operator"),
    ))
    for prefix, body, marker, kind in cases:
        starts = [i for i in range(len(body)) if body.startswith(marker, i)]
        result = run(executable, "--no-std", "--emit", "types", "--literal-code", prefix + body + " }")
        check([(line, col, code) for _, line, col, _, _, code in diagnostics(result)]
              == [(1, len(prefix) + i + 1, kind) for i in starts], f"{body}: {result.stderr.decode()}")

    legal = ("void f(i32*? u, []i32()? c) { bool a = u == void; bool b = u == (void); bool d = (void) != c; "
             "i32*?! p = void; []i32()? callable = void; p = (void); f((void), void); } "
             "void delayed<type T>(T x) { x + void; bool absent = x == void; } "
             "i32 selected() => if (true) 1 else (void + void); "
             "i32 selectedGeneric<type T>() => if (true) 1 else (void == void);")
    result = run(executable, "--no-std", "--emit", "types", "--literal-code", legal)
    check(result.returncode == 0 and not diagnostics(result), result.stderr.decode())


def check_nested_comparisons_and_lambdas(executable: Path) -> None:
    setup = ("type A { public i32 n; public A own(self) => {n = self.n}; public i32 i(self) => self.n; "
             "A op&(self, i32 v) => {n = v}; bool op<(self, i32 v) => self.n < v; } "
             "i32 asNumber(bool value) => if (value) 1 else 2; ")
    for count, pattern, returns in (
        (40, "a.own() < (if (q) asNumber(@) else 2)", "bool"),
        (40, "a.own() < (match key { 0 => asNumber(@); else => 2; })", "bool"),
        (40, "a.own() & (if (q) ([]i32() { return 1; })() + (@).i() else 2)", "A"),
        (40, "a.own() & (if (q) ([]i32() { return ([]i32() { return 1; })(); })() + (@).i() else 2)", "A"),
        (40, "a.own() & (if (q) ([]i32(i32*? p) { i32* v = p else return 1; return *v; })(void) + (@).i() else 2)", "A"),
        (40, "a.own() & (if (q) ([]i32(bool b) { for (u8! i = 0; i < 2; i++) { if b { continue; } break; } "
             "return 1; })(q) + (@).i() else 2)", "A"),
    ):
        expression = "q" if returns == "bool" else "a.own()"
        for _ in range(count):
            expression = pattern.replace("@", expression)
        source = setup + f"{returns} f(A a, bool q, u8 key) => {expression};"
        result = run(executable, "--no-std", "--emit", "mir", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, f"{pattern}: {result.stderr.decode()}")


def check_operator_paths(executable: Path) -> None:
    left = "trait N = u8 | u16; type A { i32 op+<N V>(self, V v) => 5; } "
    add = "i32 sum(A a, B b) => a + b;"
    generic = "type B { i32 op+<type V>(self, V v) => 1; } i32 f(B b) => "
    conversion = "type B { op i32(~self) => 5; } "
    cases = [
        (left + "type B {} " + add, "type.constraint"),
        (left + "type B { i32 op+(u32 v, self) => 6; } " + add, "type.constraint"),
        (left + "type B { i32 op+<N U>(U v, self) => 6; } " + add, "type.constraint"),
        ("type A { i32 op+<type V>(self, V v) if V == u8 => 5; } type B { i32 op+(A v, self) => 6; } " + add,
         "type.declaration-condition"),
        ("type B {} i32 f(B b) => b:op-(b);", "resolve.type-member"),
        ("type B {} i32 g<type T>(T b) => b:op-(b); i32 f() => g(B {});", "resolve.type-member"),
        ("type B { i32 op-(self) => 1; } i32 f(B* p) => p:op-(*p);", "resolve.type-member"),
        ("type B { i32 op-(self) => 1; } i32 f(B b) => b:op-<u8>(b);", "type.argument-count"),
        (generic + "B:op+<u8, u16>(b, 1);", "type.argument-count"),
        (generic + "B:op+<U := u8>(b, 1);", "type.argument-name"),
        (generic + "B:op+<u8>(b, 1u16);", "type.mismatch"),
        (generic + "b:op+(b, 1);", "type.deduction-missing"),
        ("trait E {} type B { i32 op+<E V>(self, V v) => 5; } i32 f(B b) => b:op+<u8>(b, 1);", "type.constraint"),
        ("type B { bool op<<type V>(self, V v) => true; } bool f(B b) => B:op<<u8>(b, 1u16);", "type.mismatch"),
        (conversion + "i32 main() { B b {}; return B:op i32(~b); }", "type.conversion-path"),
        (conversion + "i32 f(~B b) => b:op i32(~b);", "type.conversion-path"),
        (conversion + "void f() { auto g = B:op i32; }", "type.conversion-path"),
        ("trait S { op i32(~self); } type B { trait S { op i32(~self) => 5; } } "
         "i32 main() { B b {}; return (S in B):op i32(~b); }", "type.conversion-path"),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "mir", "--literal-code", code)
        actual = [kind for *_, kind in diagnostics(result)]
        check(actual == [expected], f"{code}: {actual} {result.stderr.decode()}")
        if expected == "type.conversion-path":
            check(b"help: Use `as`" in result.stderr, f"missing conversion suggestion: {result.stderr.decode()}")

    source = "type B { i32 op-(self) => 42; } B make() => B {}; i32 f(B b) => make():op-(b);"
    result = run(executable, "--emit", "mir", "--literal-code", source)
    check(result.returncode == 0 and result.stderr.count(b"warning[type.unevaluated-path]") == 1, result.stderr.decode())


def check_trait_operators(executable: Path, root: Path) -> None:
    library = write(root, "operators.aoo", "module ops; export trait Negate { i32 op-(self); } "
                    "export trait Negative = Negate; export type T { trait Negate { i32 op-(self) => 42; } }")
    caller = write(root, "visible.aoo", "import ops:T; import ops:Negative as N; i32 read(T t) => -t;")
    check(run(executable, "--emit", "types", library, caller).returncode == 0, "an imported trait alias should supply unary minus")
    source = ("import module ops; import ops:T; i32 read(T t) { { trait N = ops:Negate; "
              "trait Also = N; i32 inside = -t; } return -t; }")
    caller = write(root, "local.aoo", source)
    result = run(executable, "--emit", "types", caller, library)
    check([(col, code) for _, _, col, _, _, code in diagnostics(result)]
          == [(source.rindex("-t") + 1, "type.unary-operator")], result.stderr.decode())
    source = "type T { T op+(self, T other) => T {}; T op+(T other, self) => T {}; }"
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0 and result.stderr.count(b"warning[type.unused-right-operator]") == 1,
          result.stderr.decode())