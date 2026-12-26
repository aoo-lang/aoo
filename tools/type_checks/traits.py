from pathlib import Path

from test_frontend import check, diagnostic_messages, diagnostics, run, ROOT
from test_modules import write


def check_traits(executable: Path, root: Path) -> None:
    library = write(root, "read.aoo", "module reading; export trait Read { i32 read(self); } "
                    "export trait Reader = Read; export type Item { trait Read { i32 read(self) => 42; } }")
    source = ("import module reading; import reading:Item; i32 use(Item x) { "
              "{ trait Local = reading:Read; i32 y = x.read(); } return x.read(); }")
    caller = write(root, "use.aoo", source)
    result = run(executable, "--emit", "types", caller, library)
    check([(col, code) for _, _, col, _, _, code in diagnostics(result)]
          == [(source.rindex("read()") + 1, "type.unknown-member")], result.stderr.decode())
    caller = write(root, "reader.aoo", "import reading:{Item, Reader}; i32 use(Item x) => x.read();")
    for inputs in [(caller, library), (library, caller)]:
        result = run(executable, "--emit", "mir", *inputs)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    library = write(root, "convert.aoo", "module convert; export trait Into<type T> { T get(self); } "
                    "export trait Integer = Into<i32>; export type Box { "
                    "trait Into<i32> { i32 get(self) => 42; } trait Into<u8> { u8 get(self) => 1; } }")
    caller = write(root, "integer.aoo", "import convert:{Integer, Box}; i32 get(Box b) => b.get();")
    for inputs in [(caller, library), (library, caller)]:
        result = run(executable, "--emit", "mir", *inputs)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    cases = [
        ("trait Loop<type T> = Loop<T>; bool f() => Loop<i32> in i32;", "type.declaration-cycle"),
        ("trait Small = u8; void g<Small T>(T x) {} void f() { g(5u16); }", "type.constraint"),
        ("trait M {} enum E for M { Bad(u8) }", "type.trait-payload"),
        ("trait M { i32 f(self); } type T { trait M { u16 f(self) => 1; } }", "type.trait-signature"),
        ("trait M { i32 f(self); } type T { trait M { i32 f(self!) => 1; } }", "type.trait-signature"),
        ("trait M { void f(self); void f(self); }", "type.duplicate-member"),
        ("trait M {} type T {} i32 read<M U>(U obj) => 1; i32 f(T x) => read(x);", "type.constraint"),
        ("trait M {} type T {} type Box<M U> {} void f(Box<T> x) {}", "type.constraint"),
        ("trait M {} type T {} void f(T x) { M* p = &x as M*; }", "type.trait-cast"),
        ("trait M { i32 read(self) => self.n; } type T { public i32 n; trait M {} }", "type.unknown-member"),
        ("trait M {} type T { trait M if false {} } void f(T x) { M* p = &x as M*; }", "type.trait-cast"),
        ("trait M {} void f(M x) {}", "type.trait-value"),
        ("trait M {} void f(M* p) { p[0]; }", "type.pointer-size"),
        ("trait M {} type T { trait M {} } void f(T*? p) { M* q = p as M*; }", "type.trait-cast"),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        actual = [kind for *_, kind in diagnostics(result)]
        check(result.returncode == 1 and actual == [expected], f"{code}: {actual} {result.stderr.decode()}")


def check_trait_rules(executable: Path, root: Path) -> None:
    library = write(root, "private.aoo", "module data; export type Cell { i32 n; i32 get(self) => self.n; }")
    reader = write(root, "access.aoo", "module access; import data:Cell; export trait Read { i32 read(self); } "
                   "trait Read in Cell { i32 read(self) { Cell copy {n = self.n}; return copy.get(); } }")
    caller = write(root, "client.aoo", "import data:Cell; import access:Read; i32 f(Cell c) => c.read();")
    for inputs in [(library, reader, caller), (caller, reader, library)]:
        result = run(executable, "--emit", "mir", *inputs)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    valid = ("trait Into<type Zed> {} trait S { i32 f<type X, Into<X> U>(self, U u); } "
             "type T { trait S { i32 f<type Y, Into<Y> Z>(self, Z z) => 1; } } "
             "void reflect() { auto name = S:trait:name; }")
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", valid)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    cases = [
        ("trait D { i32 bad(self, type(self) other) => other.x; } "
         "type T { public i32 x; trait D {} }", ["type.unknown-member"]),
        ("trait D<type U> { i32 g(self) { auto p = &self; return p->n; } } "
         "type T { public i32 n = 1; trait D<u8> {} }", ["type.unknown-member"]),
        ("trait D { i32 g<type U>(self, U x) { auto p = &self; return p->n; } } "
         "type T { public i32 n; trait D {} } i32 f(T t) => t.g(3u8);", ["type.unknown-member"]),
        ("trait P {} trait D { i32 f(self) => g(self); } i32 g<P U>(U u) => 1; "
         "type T { trait D {} }", ["type.constraint"]),
        ("trait D { i32 wrong(self) => -self; } type T { i32 op-(self) => 1; trait D {} }", ["type.unary-operator"]),
        ("trait Number = u8 | u16; "
         "i32 describe<type T>(T v) { if T in Number { return missing(); } else { return 3; } } i32 f() => describe(1u16);", ["type.unknown-name"]),
        ("trait R {} type T { i32 n; i32 p(self) => 0; } trait R in T {} "
         "i32 f(T x) => x.n + x.p();", ["type.private-field", "type.private-field"]),
        ("trait R {} type T { i32 n; } trait R in T {} T f() => T {n = 1};", ["type.private-field"]),
        ("trait Into<type U> {} type T { trait Into<u8> {} } "
         "void g<type X, Into<X> U>(U u) {} void f(T t) { g<i32>(t); }", ["type.constraint"]),
        ("trait M {} type T {} void g<trait R, R U>(U u) {} void f(T t) { g<M>(t); }", ["type.constraint"]),
        ("trait Into<type U> {} type T { trait Into<u8> {} } "
         "type Box<type X, Into<X> U> {} void f(Box<u16, T> t) {}", ["type.constraint"]),
        ("trait M {} type T {} type Box<trait R, R U> {} void f(Box<M, T> t) {}", ["type.constraint"]),
        ("trait Show {} type M = u16!; trait Show in M {} trait Show in u16 {}", ["type.trait-mutable-target"]),
        ("trait Show {} type Box<type T> {} trait Show in Box<type T>! {}", ["type.trait-mutable-target"]),
        ("trait C { op i32(~self); op u8(~self); } type T { trait C { op i32(~self) => 2; } }", ["type.trait-required"]),
        ("trait C { op i32(~self); } type T { trait C { op i32(~self) => 2; op u8(~self) => 1; } }", ["type.trait-member"]),
        ("trait S { i32 g<type V>(self, V v); } type T { trait S { i32 g<type W>(self, W w) => 0; } } "
         "enum E for S { Some(T), None }", ["type.trait-payload"]),
        ("trait S { V g<type V>(self, V v) => v; } enum E for S { None }", ["type.trait-payload"]),
        ("trait P {} trait S { i32 f<type U>(self, U u); } "
         "type T { trait S { i32 f<P U>(self, U u) => 1; } }", ["type.trait-signature"]),
        ("trait S { i32 f<u64 N>(self); } type T { trait S { i32 f<u8 N>(self) => 1; } }", ["type.trait-signature"]),
        ("trait P {} trait Q {} trait S { i32 f<P U>(self, U u); } "
         "type T { trait S { i32 f<Q V>(self, V v) => 1; } }", ["type.trait-signature"]),
        ("trait S { i32 f<enum U>(self); } type T { trait S { i32 f<type T1>(self) => 1; } }", ["type.trait-signature"]),
        ("trait S { i32 f(self, i32 n := 3); } "
         "type T { trait S { i32 f(self, i32 k := 3) => k; } }", ["type.trait-default"]),
        ("trait S { i32 f<type U>(self); } type T { trait S { i32 f<type V := i32>(self) => 1; } }", ["type.trait-default"]),
        ("trait S { i32 f(self, i32 n); } type T { trait S { i32 f(self, i32 k) => k; } } "
         "i32 g(T t) => t.f(k := 1);", ["type.argument-name"]),
        ("trait S { i32 f<type U>(self); } type T { trait S { i32 f<type V>(self) => 1; } } "
         "i32 g(T t) => t.f<V := u8>();", ["type.argument-name"]),
        ("trait Linked { type(self)*? next; } type T { u8*? next; trait Linked {} }", ["type.trait-field"]),
        ("trait Linked { type(self)*? next; } void use(Linked* p) { auto n = p->next; }", ["type.trait-pointer-member"]),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        errors = diagnostics(result)
        actual = [kind for *_, kind in errors]
        check(result.returncode == 1 and actual == expected, f"{code}: {actual} {result.stderr.decode()}")
        if expected == ["type.trait-pointer-member"]:
            check(b"next" in result.stderr and errors[0][2] == code.index("->next") + 3,
                  "trait pointer member error should point to the field name")
        if expected == ["type.trait-field"]:
            check(b"T*?" in result.stderr and b"deferred" not in result.stderr, "wrong self type in field diagnostic")
        if expected == ["type.trait-payload"]:
            check(errors[0][2] == code.index("None") + 1, "expected the error on the payloadless variant")
        if expected == ["type.trait-mutable-target"]:
            check(errors[0][2] == code.index(" in ") + len(" in ") + 1 and b"outermost `!`" in result.stderr,
                  "expected the error and mutability hint at the implementation target")
    valid = "trait Linked { type(self)*? next; } void use(Linked* p) {}"
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", valid)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def check_trait_path_calls(executable: Path) -> None:
    basic = "trait S { i32 f(self); } type T { trait S { i32 f(self) => 1; } } "
    parametric = "trait S<type U> { i32 f(self); } type T { trait S<u8> { i32 f(self) => 1; } } "
    for code in (
        basic + "i32 call(T t) => S:f(t);",
        basic + "trait A = S; i32 call(T t) => A:f(t);",
        basic + "trait A = S & S; i32 call(T t) => A:f(t);",
        basic + "i32 call(T t) => (S & S):f(t);",
        parametric + "i32 call(T t) => S<u8>:f(t);",
        basic + "i32 call<trait R, R U>(U t) => R:f(t); i32 use(T t) => call<S>(t);",
    ):
        result = run(executable, "--emit", "mir", "--no-std", "--literal-code", code)
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    cases = (
        (basic + "trait B {} trait A = S & B; i32 call(T t) => A:f(t);", "type.trait-path", b"single concrete trait"),
        (basic + "trait B {} i32 call(T t) => (S & B):f(t);", "type.trait-path", b"single concrete trait"),
        (parametric + "i32 call(T t) => S:f(t);", "type.trait-path", b"compile-time arguments"),
        (parametric + "i32 call(T t) => S<>:f(t);", "type.trait-path", b"compile-time arguments"),
        ("trait S { i32 f(); } i32 call() => S:f();", "type.trait-path", b"no receiver"),
        (basic + "void call() { auto f = S:f; }", "type.trait-path", b"function value"),
        (basic + "i32 call(T* p) => S:f(p);", "type.trait-missing", b"`*p`"),
        (basic + "i32 call(u8 value) => S:f(value);", "type.trait-missing", b"does not implement"),
        (basic + "i32 call(S* p) => S:f(*p);", "type.trait-dereference", b"`->`"),
        (basic + "i32 call(T t) => S:missing(t);", "type.unknown-member", b"requested member"),
        ("trait S { i32 n; } type T { public i32 n; trait S {} } i32 call(T t) => S:n(t);",
         "type.trait-field", b"requires a value"),
        ("trait S { private i32 f(self) => 0; } type T { trait S {} } i32 call(T t) => S:f(t);",
         "type.private-field", b"private"),
        ("trait S { i32 op-(self); } void call() { auto f = S:op-; }", "type.trait-path", b"function value"),
    )
    for code, kind, message in cases:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        check(result.returncode == 1 and [error[-1] for error in diagnostics(result)] == [kind] and message in result.stderr,
              f"{code}: {result.stderr.decode()}")

    receiver = (
        "enum Color { Red } trait Tr { i32 f(self); i32 op+(self, i32 r); } "
        "type T { public i32 n; public i32 f(self) => self.n; "
        "trait Tr { i32 f(self) => self.n; i32 op+(self, i32 r) => self.n + r; } } "
        "i32 call(bool b) => "
    )
    guidance = "The receiver has no expected type. Write its type explicitly."
    for expr, marker, kind, message in (
        ("Tr:f({n = 1})", "{n = 1}", "type.argument-type", guidance),
        ("Tr:f([1])", "[1]", "type.argument-type", guidance),
        ("Tr:f(({n = 1}))", "({n = 1})", "type.argument-type", guidance),
        ("Tr:op+({n = 1}, 1)", "{n = 1}", "type.argument-type", guidance),
        ("Tr:f(void)", "void", "type.argument-type", guidance),
        ("Tr:op+(void, 1)", "void", "type.argument-type", guidance),
        ("Tr:f(Red)", "Red", "type.unknown-name", "No binding for `Red` in this context."),
        ("Tr:f((if (b) void else void))", "void", "type.null-context",
         "The `null` value requires a nullable pointer or closure type."),
    ):
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", receiver + expr + ";")
        actual = [(int(header[2]), int(header[3]), header[6], header[7], text)
                  for header, text in diagnostic_messages(result)]
        expected = [(1, len(receiver) + offset + 1, "error", kind, message)
                    for offset in range(len(expr)) if expr.startswith(marker, offset)]
        check(result.returncode == 1 and actual == expected, f"{expr}: {result.stderr.decode()}")

    for expr in ("(Tr in T):f({n = 1})", "T:f({n = 1})"):
        result = run(executable, "--emit", "mir", "--no-std", "--literal-code", receiver + expr + ";")
        check(result.returncode == 0 and not result.stderr, f"{expr}: {result.stderr.decode()}")

    code = basic + "T make() => {}; i32 call(T t) => (S in make()):f(t);"
    result = run(executable, "--emit", "mir", "--no-std", "--literal-code", code)
    check(result.returncode == 0 and result.stderr.count(b"type.unevaluated-path") == 1, result.stderr.decode())

    operators = (
        "trait S { type(self) op+(self, i32 r); type(self) op+(i32 l, self); "
        "void g(self!, i32 p1 := 1, i32 p2 := 2); } "
        "type N { public i32 n; N op+(self, i32 r) => {n = self.n + r}; "
        "N op+(i32 l, self) => {n = l + self.n}; "
        "trait S { N op+(self, i32 r) => {n = self.n + r}; N op+(i32 l, self) => {n = l + self.n}; "
        "void g(self!, i32 p1, i32 p2) {} } } "
    )
    for expression, kind, marker, message in (
        ("S:op+(nope, 1)", "type.unknown-name", "nope", b"nope"),
        ("S:op+(n, true)", "type.mismatch", "true", b"bool"),
        ("S:op+(n, 1u8)", "type.mismatch", "1u8", b"u8"),
        ("S:op+(true, n)", "type.mismatch", "true", b"bool"),
        ("S:op+(true, 1u8)", "type.trait-missing", "true", b"bool"),
        ("S:op+(pointer, 1)", "type.trait-missing", "pointer", b"`*p`"),
        ("S:g(p2 := 5, n!)", "type.argument-style", "n!", b"positional argument"),
        ("S:g(p2 := 5)", "type.argument-count", "(p2", b"receiver"),
    ):
        prefix = operators + "void call(N! n, N* pointer) { "
        code = prefix + expression + "; }"
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        actual = [(line, column, code) for _, line, column, _, _, code in diagnostics(result)]
        check(actual == [(1, len(prefix) + expression.index(marker) + 1, kind)] and message in result.stderr,
              f"{expression}: {result.stderr.decode()}")

    enum_receiver = ("enum N { One, N op+(self, i32 r) => N:One; } trait S { type(self) op+(self, i32 r); } "
                     "trait S in N { N op+(self, i32 r) => N:One; } N call() => ")
    for path in ("(S in N)", "N"):
        result = run(executable, "--emit", "mir", "--literal-code", enum_receiver + f"{path}:op+(One, 1);")
        check(result.returncode == 0 and not result.stderr, result.stderr.decode())
    code = enum_receiver + "S:op+(One, 1);"
    result = run(executable, "--emit", "types", "--literal-code", code)
    check([(column, kind) for _, _, column, _, _, kind in diagnostics(result)]
          == [(code.rindex("One") + 1, "type.unknown-name")], result.stderr.decode())

    for path in ("S", "(S in N)", "N"):
        for receiver in (0, 1):
            expression = "n"
            for _ in range(40):
                operands = f"{expression}, 1" if receiver == 0 else f"1, {expression}"
                expression = f"{path}:op+({operands})"
            code = operators + f"N nested(N n) => {expression};"
            result = run(executable, "--emit", "mir", "--no-std", "--literal-code", code)
            check(result.returncode == 0 and not result.stderr, f"{path}, receiver {receiver}: {result.stderr.decode()}")

    contextual = (
        operators
        + "trait Scale { i32 op*<type U>(self, U factor); } "
        "trait Scale in N { i32 op*<type U>(self, U factor) => self.n * (factor as i32); } "
        "trait Text { i32 op-(self, u16[2] text); } "
        "trait Text in N { i32 op-(self, u16[2] text) => self.n; } "
        "trait Maybe { i32 op/(self, N*? pointer); } "
        "trait Maybe in N { i32 op/(self, N*? pointer) => self.n; } "
        "N right(N n) => S:op+(1, n); N left(N n) => S:op+(n, 1); "
        "N withInitializer() => (S in N):op+({n = 1}, 1); "
        "N withRightInitializer() => N:op+(1, {n = 1}); "
        "N withBranch(N n, bool flag) => S:op+(n, if (flag) 1 else 2); "
        "N withExplicitBranch(N n, bool flag) => (S in N):op+(n, if (flag) 1i32 else -2); "
        "i32 withQuoted(N n) => Text:op-(n, \"ab\"); i32 withVoid(N n) => Maybe:op/(n, void); "
        "i32 generic(N n) => Scale:op*<i32>(n, 2) + Scale:op*(n, 2i32) + (Scale in N):op*(n, 2i32); "
        "N rightPack(N n, i32... values) => S:op+(...values, n); "
        "N leftPack(N n, i32... values) => (S in N):op+(n, ...values); "
        "N expanded(N n) => leftPack(rightPack(n, 1), 2);"
    )
    result = run(executable, "--emit", "mir", "--no-std", "--literal-code", contextual)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def check_trait_instances(executable: Path, root: Path) -> None:
    unused = ("trait D<type U> { i32 f(self, U u) => u as i32; U literal(self) => 5; } "
              "trait M { i32 f<type U>(self, U u) => u as i32; } "
              "trait Field<type U> { U value; i32 read(self) => self.value as i32; }")
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", unused)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    path = "type T { public i32 f() => 42; } T make() => T {}; i32 main() => make():f();"
    result = run(executable, "--emit", "types", "--no-std", "--literal-code", path)
    messages = [(header[6], header[7]) for header, _ in diagnostic_messages(result)]
    check(result.returncode == 0 and messages == [("warning", "type.unevaluated-path")],
          result.stderr.decode())

    client = ROOT / "tools" / "run" / "trait_order_client.aoo"
    missing = write(root, "missing_impl.aoo", "module requirements; export trait H { i32 h(self); } "
                    "export trait D<H U> { i32 g(self, U u); } export type Q {}")
    for inputs in ((client, missing), (missing, client)):
        result = run(executable, "--emit", "types", "--no-std", *inputs)
        errors = [(source, kind) for source, *_, kind in diagnostics(result)]
        check(result.returncode == 1 and errors == [(str(client), "type.constraint")], result.stderr.decode())

    constrained = "trait H {} trait D<H U> {} type Q {} "
    wrapped = "trait H {} type W<H U> {} type Q {} "
    cases = [
        ("trait D<type U> { i32 g(self, U u) => u as i32; } type Q {} type T { trait D<Q> {} }", ["type.cast"]),
        ("trait D { i32 g<type U>(self, U u) => u as i32; } type Q {} type T { trait D {} } "
         "i32 bad(T t, Q q) => t.g(q);", ["type.cast"]),
        ("trait D<type U> { i32 g(self, U u) => self.e(); } type T { public i32 e(self) => 1; trait D<u8> {} }",
         ["type.unknown-member"]),
        ("trait D { i32 g<type U>(self, U u) => type(self):zz(); } type T { public i32 zz() => 1; trait D {} } "
         "i32 f(T t) => t.g(1u8);", ["resolve.type-member"]),
        ("trait D<type U> { i32 g(self) => self:zz(); }", ["resolve.type-member"]),
        ("trait D { i32 g<type U>(self) => type(self):zz(); }", ["resolve.type-member"]),
        ("trait D<type U> { i32 g(self) { auto p = &self; return p->n; } }", ["type.unknown-member"]),
        (constrained + "type T { trait D<Q> {} }", ["type.constraint"]),
        (constrained + "type T { trait D<i32> {} }", ["type.constraint"]),
        (constrained + "type T { trait D<T> {} }", ["type.constraint"]),
        (constrained + "trait DQ = D<Q>; type T { trait DQ {} }", ["type.constraint"]),
        (constrained + "trait A<type X> = D<X>; type T { trait A<Q> {} }", ["type.constraint"]),
        (constrained + "type W<type U> { trait D<U> {} } void f(W<Q> q) {}", ["type.constraint"]),
        (constrained + "type W<type U> {} trait D<Q> in W<u8> {}", ["type.constraint"]),
        ("trait H { i32 h(self); } trait D<H U> { i32 g(self, U u); } type T {} type Q {} "
         "trait D<Q> in T { i32 g(self, Q u) => u.h(); } i32 f(T t, Q q) => t.g(q);", ["type.constraint"]),
        (wrapped + "trait P<type U> { i32 f(self, U u) => 1; } type T { trait P<W<Q>> {} }", ["type.constraint"]),
        (wrapped + "trait P { i32 f(self) => 1; } trait P in W<Q> {}", ["type.constraint"]),
        ("type T {} i32 k<type U>() => U:zz(); i32 f() => k<T>();", ["resolve.type-member"]),
        ("type T {} i32 k(T t) => t:zz();", ["resolve.type-member"]),
        ("trait S { i32 f() => 1; } type T { trait S {} } i32 k<type U>() => U:f(); i32 g() => k<T>();",
         ["resolve.type-member"]),
        ("trait S { i32 f(self) => 1; } type T { trait S {} } i32 k(T t) => t:f(t);", ["resolve.type-member"]),
        ("trait D { i32 f() => 1; i32 g(self) { self:zz(); type(self):zz(); self:f(); return (D in type(self)):f(); } }",
         ["resolve.type-member"] * 3),
        ("trait E { i32 e(self); } trait D { i32 g(self) => (E in self).e(); } type T { trait D {} }",
         ["type.trait-missing"]),
        ("trait E<type U> { i32 e(self) => 1; } trait D { i32 g(self) => (E<i32> in self).e(); } "
         "type T { trait E<u8> {} trait D {} }", ["type.trait-missing"]),
        ("trait E { i32 e(self); } trait D { i32 g(self) { if E in self { return self.e(); } return 0; } } "
         "type T { trait E { i32 e(self) => 1; } trait D {} }", ["type.unknown-member"]),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "types", "--no-std", "--literal-code", code)
        actual = [kind for *_, kind in diagnostics(result)]
        check(result.returncode == 1 and actual == expected, f"{code}: {actual} {result.stderr.decode()}")


def check_trait_specialization(executable: Path) -> None:
    positive = ("trait P {} trait D { i32 f(self) => g(self); } i32 g<P U>(U u) => 1; "
                "type T { trait D {} trait P {} }")
    result = run(executable, "--emit", "mir", "--literal-code", positive)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    value = "i32 f<type U, U X>() => 1; "
    apply = "i32 apply<[]i32() F>() => F(); "
    cases = [
        (value + "i32 main() => f<i32[], 5>();", "type.comptime-parameter"),
        ("i32 f<type U, U X := 0>() => 1; i32 main() => f<i32[]>();", "type.comptime-parameter"),
        ("type B<type U, U X> {} void f(B<u8[], 0> b) {}", "type.comptime-parameter"),
        ("trait H<type U, U X> {} type B { trait H<i32[], 0> {} }", "type.comptime-parameter"),
        ("type B<type U> { public i32 f<U X>(self) => 1; } i32 g(B<u8[]> b) => b.f<0>();", "type.comptime-parameter"),
        (value + "i32 main() => f<i32, true>();", "type.mismatch"),
        (value + "i32 main() => f<i32, 5u8>();", "type.mismatch"),
        (value + "i32 g(i32 x) => f<i32, x>();", "type.comptime-value"),
        ("i32 f<type U, U[2] X>() => 1; i32 main() => f<u8, [2, true]>();", "type.mismatch"),
        ("i32 f<type U, U N>(U y) => N; i32 main() => f<N := false>(1i32);", "type.mismatch"),
        ("type W<type U> { public i32 f<U X>(U u) => 1; } i32 main() => W:f<true>(3u8);", "type.mismatch"),
        ("i32 f<type U, U N>(u8[N] a) => 1; i32 g(u8[1] a) => f<i32[]>(a);", "type.comptime-parameter"),
        ("i32 f<type U, U N>(u8[N] a) => 1; i32 g(u8[2] a) => f<i32, 2>(a);", "type.array-length"),
        ("i32 f<type U, U N>(u8[N] a) => 1; i32 g(u8[256] a) => f<u8>(a);", "type.array-length"),
        ("trait H<type U> { i32 g<U X>(self); } type B { trait H<i32> { i32 g<u8 Y>(self) => 1; } }",
         "type.trait-signature"),
        ("trait H<type U> { i32 g<U X>(self); } type B { trait H<i32> { i32 g<i32 Y>(self) => Y; } } "
         "i32 h(B b) => b.g<true>();", "type.mismatch"),

        ("type B { i32 op+<type V>(self, V v) => 5; } i32 f(B b) => b + 1;", "type.deduction-missing"),
        ("type B { i32 op+<type V>(self, i32 v) => 5; } i32 f(B b) => B:op+(b, 1i32);", "type.deduction-missing"),
        ("type B { i32 n = 8; i32* op[]<type V>(self, usize v) => &self.n; } i32 f(B b) => b[0];",
         "type.deduction-missing"),
        ("type B { bool op if<type U>(self) => true; } i32 f(B b) { if b { return 0; } return 1; }",
         "type.deduction-missing"),
        ("trait H { bool op==<type U>(self, i32 x); } type T { trait H { bool op==<type V>(self, i32 x) => true; } } "
         "bool f(T t) => t == 5;", "type.deduction-missing"),
        ("trait H { i32 op+<type T>(self, u8 t); } type B { trait H { i32 op+<type X>(self, u8 x) => 3; } } "
         "enum M for H { V(B) } i32 f(M m) => m + 1u8;", "type.deduction-missing"),
        ("trait E {} type B { i32 op+<E T>(self, T t) => 5; } i32 f(B b) => b + 1u8;", "type.constraint"),
        ("trait E {} type B { i32 op+<E T>(T t, self) => 5; } i32 f(B b) => 1u8 + b;", "type.constraint"),
        ("trait E {} type B { i32 op+<E T>(self, T t) => 5; } i32 f(B b) => B:op+(b, 1u8);", "type.constraint"),
        ("trait E {} trait H { i32 op+<E T>(self, T t) => 3; } type B { trait H {} } i32 f(B b) => b + 1u8;",
         "type.constraint"),
        ("trait E {} trait H { i32 op+<E T>(self, T t); } type B { trait H { i32 op+<E X>(self, X x) => 3; } } "
         "enum M for H { V(B) } i32 f(M m) => m + 1u8;", "type.constraint"),
        ("trait R<type U> {} type B<type U> { i32 op+<R<U> V>(self, V v) => 9; } "
         "type A { trait R<i32> {} } i32 f(B<u8> b, A a) => b + a;", "type.constraint"),
        ("trait R<type U> {} trait T<type U> { i32 op+<R<U> V>(self, V v) => 8; } "
         "type B { trait T<u8> {} } type A { trait R<i32> {} } i32 f(B b, A a) => b + a;", "type.constraint"),
        ("type T { i32 op+<type V>(self, V v) if V == i32 => 1; } i32 f(T t) => t + 1u8;", "type.declaration-condition"),

        (apply + "type T {} i32 g<type U>() => apply<U:missing>(); i32 main() => g<T>();", "resolve.type-member"),
        (apply + "type T { public bool f() => true; } i32 g<type U>() => apply<U:f>(); i32 main() => g<T>();",
         "type.mismatch"),

        ("trait E {} i32 useE<E U>(U u) => 1; trait D { i32 g(self) => useE(self); } "
         "type A { trait D {} trait E {} } type B { trait D {} }", "type.constraint"),
        ("trait E {} type W<E U> {} trait D { i32 f(self) { W<type(self)> a {}; return 0; } } type B { trait D {} }",
         "type.constraint"),
        ("trait E {} trait H<E U> {} trait D { i32 f(self) { if H<type(self)> in self { return 2; } return 0; } } "
         "type B { trait D {} }", "type.constraint"),
        ("trait E { i32 e(self) => 1; } trait D { E* g(self) => &self as E*; } "
         "type A { trait D {} trait E {} } type B { trait D {} }", "type.trait-cast"),
        ("trait E { void e(self!); } trait D { E!* g(self!) => &self! as E!*; } type B { trait D {} }", "type.trait-cast"),
    ]
    for code, expected in cases:
        result = run(executable, "--emit", "types", "--literal-code", code)
        actual = [kind for *_, kind in diagnostics(result)]
        check(actual == [expected], f"{code}: {actual} {result.stderr.decode()}")

    defaults = [
        ("i32 hid() => 1; trait S { i32 f(self, i32 a := hid()); } type B { trait S { i32 f(self, i32 x) => x; } } "
         "i32 main() { B t {}; return t.f(); }", "type.default-constant"),
        ("i32 n = 1; trait S { i32 f(self, i32* a := &n); } type B { trait S { i32 f(self, i32* x) => *x; } } "
         "i32 main() { B t {}; return t.f(); }", None),
        ("i32 g() => 2; trait S { i32 f(self, i32 n := g()); } type T { trait S { i32 f(self, i32 n) => n; } } "
         "i32 f(S* p) => p->f();", "type.default-constant"),
        ("i32 g() => 2; trait S { i32 f<type U>(self, U x, i32 n := g()); } "
         "type T { trait S { i32 f<type U>(self, U x, i32 n) => n; } } i32 f(T t) => t.f(1u8);", "type.default-constant"),
    ]
    for code, expected in defaults:
        for stage in ("types", "mir"):
            result = run(executable, "--emit", stage, "--literal-code", code)
            actual = [kind for *_, kind in diagnostics(result)]
            check(actual == ([expected] if expected else []), f"{stage}: {code}: {actual} {result.stderr.decode()}")