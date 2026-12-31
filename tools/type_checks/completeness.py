"""Regression probes for the first language-completeness review."""

from pathlib import Path

from test_frontend import check, diagnostic_messages, diagnostics, run
from test_modules import write


def verify(executable: Path, source: str, marker: str = "", code: str = "", *,
           shipped_std: bool = False, stage: str = "types", previous: str = "") -> None:
    output = run(executable, "--emit", stage, "--literal-code", source, shipped_std=shipped_std)
    actual = [(path, line, column, kind) for path, line, column, _, _, kind in diagnostics(output)]
    expected: list[tuple[str, int, int, str]] = []
    if marker:
        at = source.rindex(marker)
        expected.append(("<literal-code>", source.count("\n", 0, at) + 1, at - source.rfind("\n", 0, at), code))
    check(actual == expected, f"{source}\nExpected {expected}, got {actual}.\n{output.stderr.decode()}")
    if previous:
        at = source.index(previous)
        line = source.count("\n", 0, at) + 1
        column = at - source.rfind("\n", 0, at)
        location = f"<literal-code>:{line}:{column}"
        check(any(line.startswith("note:") and location in line for line in output.stderr.decode().splitlines()), output.stderr.decode())


def expect_messages(executable: Path, source: str, stage: str, shipped_std: bool, *messages: tuple[str, str, str]) -> None:
    output = run(executable, "--emit", stage, "--literal-code", source, shipped_std=shipped_std)
    diagnostics(output)
    actual = [(item[1], int(item[2]), int(item[3]), item[6], item[7]) for item, _ in diagnostic_messages(output)]
    expected: list[tuple[str, int, int, str, str]] = []
    for marker, severity, code in messages:
        start = source.index(marker)
        expected.append(("<literal-code>", source.count("\n", 0, start) + 1, start - source.rfind("\n", 0, start), severity, code))
    check(sorted(actual) == sorted(expected), f"{source}\nExpected {expected}, got {actual}.\n{output.stderr.decode()}")


def check_noreturn_constructs(executable: Path) -> None:
    issue = "type.noreturn-attribute"
    for written in ("T[]", "T[4]", "T*", "T?", "T!"):
        verify(executable, f"type A<type T> = {written};\ntype Bad = A<^>;", written, issue)
    for use in ("void f(A<^> a) {}", "type Holder { A<^> field; }"):
        verify(executable, "type A<type T> = T[];\n" + use, "T[]", issue)
    verify(executable, "type A<type T> = void(~T[2]);\ntype Bad = A<^>;", "T[2]", issue)
    for written in ("T[]", "T[4]", "T*"):
        verify(executable, f"type B<type T> {{ {written} field; }}\nvoid use(B<^> b) {{}}", "<^>", issue)
    verify(executable, "void reject<type T>(T* p) {}\nvoid use() { auto f = reject<^>; }", "reject<^>", issue)
    verify(executable, "type Callback<type R> = R(u8);\nvoid register<type R>(R(u8) cb) {}\n"
           "void accept(Callback<^> cb) { register(cb); }", stage="mir")


def check_parameter_blocks(executable: Path) -> None:
    issue = "type.block-parameters"
    for first, second in (("type Foo {}", "type Foo<type T> {}"),
                          ("type Foo<type T> {}", "type Foo {}"),
                          ("enum Foo { A }", "enum Foo<type T> {}"),
                          ("enum Foo<type T> { A }", "enum Foo {}")):
        verify(executable, f"{first}\n{second}", second, issue, previous=first)
    verify(executable, "type Foo {}\ntype Foo<type T> { public u8 read(self) => 1; }\n"
           "u8 read(Foo x) => x.read();", "type Foo<", issue, stage="mir", previous="type Foo {}")
    verify(executable, "type Foo<type T> if true {}\ntype Foo<type T> if T == u8 { public u8 read(self) => 1; }\n"
           "u8 read(Foo<u8> x) => x.read();", stage="mir")


def check_implementation_definitions(executable: Path) -> None:
    trait = "trait N { u8 name(self); }\n"
    nominal = "type Box<type T> {}\n"
    before = trait + nominal
    missing_member = ("trait Enabled {}\ntrait Enabled in u8 {}\ntrait N { u8 name(self) if Enabled in u8; }\n"
                      "trait N in type T[] {}", "N in", "type.trait-required")
    conditional = before + "trait N in Box<type T> if T == u8 { u8 name(self) => 7; }\nvoid use(Box<u8> x) {}"
    cases = (
        (before + "trait N in Box<type T> {}", "N in", "type.trait-required"),
        (before + "trait N in Box<type T> { u8 name(self) => 1; u8 extra(self) => 0; }", "extra", "type.trait-member"),
        (before + "trait N in Box<type T> { u16 name(self) => 1; }", "name(self)", "type.trait-signature"),
        (before + "trait N in Box<type T> { u8 name() => 1; }", "name()", "type.trait-signature"),
        (before + "trait N in Box<type T> { u8 name(self!) => 1; }", "name(self!)", "type.trait-signature"),
        (trait + "type Box<type T> { trait N {} }", "N {}", "type.trait-required"),
        (trait + "trait N in type T[] {}", "N in", "type.trait-required"),
        (before + "trait N in Box<type T> if T == u8 {}", "N in", "type.trait-required"),
        (before + "trait N in Box<type T> if T == u8 { u8 name(self) => true; }", "true", "type.mismatch"),
        (before + "trait N in Box<type T> if T == u8 { u8 name(self) => true; }\nbool applies = N in Box<u16>;", "true", "type.mismatch"),
        (before + "trait N in Box<type T> {}\nvoid use(Box<u8> x) {}", "N in", "type.trait-required"),
        ("trait P {}\ntrait P in type T[] if 1u64 {}", "1u64", "type.condition"),
        ("trait P {}\ntrait P in u8[] if 1u64 {}", "1u64", "type.condition"),
        missing_member,
        (trait + "trait N in type T[] { u8 name(self) => true; }", "true", "type.mismatch"),
        (trait + "trait N in type T[] { u8 name(self) => 1u16; }", "1u16", "type.mismatch"),
        (nominal + "trait N<type A> { A name(self); }\ntrait N<T> in Box<type T> { u8 name(self) => 0; }\nvoid use(Box<u16> x) {}",
         "name(self)", "type.trait-signature"),
        (nominal + "trait N<type A> { u8 name(self) if A == u8; }\ntrait N<T> in Box<type T> {}\nvoid use(Box<u8> x) {}",
         "N<T> in", "type.trait-required"),
    )
    for source, marker, code in cases:
        verify(executable, source, marker, code)
    for source in (
        conditional,
        nominal + "trait N<type A> { A name(self); }\ntrait N<T> in Box<type T> { u8 name(self) => 0; }",
        nominal + "trait N<type A> { u8 name(self) if A == u8; }\ntrait N<T> in Box<type T> {}\nvoid use(Box<u16> x) {}",
        "trait N { u8 name(self) if false; }\ntrait N in type T[] { u8 name(self) => true; }",
        "trait N {}\ntrait N in type T[] {}\ntrait N in type U[] if false {}\nvoid use(u8[] x) {}",
    ):
        verify(executable, source)
    verify(executable, *missing_member, shipped_std=True)
    verify(executable, conditional, shipped_std=True)


def check_duplicate_implementations(executable: Path) -> None:
    box = "type Box<type T> {}\n"
    trait = "trait P<type A> {}\n"
    alias = (trait + "type Pair<type A, type B> {}\ntype Swapped<type X, type Y> = Pair<Y, X>;\n",
             "trait P<A> in Pair<type A, type B> {}", "trait P<Y> in Swapped<type X, type Y> {}", "P<Y> in Swapped")
    cases = (
        (trait, "trait P<u8> in type T[] {}", "trait P<u8> in type U[] {}", "P<u8> in type U"),
        (trait, "trait P<u8> in type T[usize N] {}", "trait P<u8> in type U[usize M] {}", "P<u8> in type U"),
        (box + "trait P {}\n", "trait P in Box<type T> {}", "trait P in Box<type U> {}", "P in Box<type U>"),
        (box + trait, "trait P<u8> in Box<type T> {}", "trait P<u8> in Box<type U> {}", "P<u8> in Box<type U>"),
        (trait + "type Box<type T> {\n", "trait P<u8> {}", "trait P<u8> {} }", "P<u8> {}"),
        (trait, "type Box<type T> { trait P<u8> {} }", "trait P<u8> in Box<type U> {}", "P<u8> in Box<type U>"),
        alias,
    )

    def reject_duplicate(prefix: str, first: str, second: str, marker: str, *, shipped_std: bool = False) -> None:
        source = prefix + first + "\n" + second
        previous = first[first.index("trait "):]
        verify(executable, source, marker, "type.duplicate-implementation", previous=previous, shipped_std=shipped_std)

    for case in cases:
        reject_duplicate(*case)
    disjoint = ("trait Number {}\ntrait Number in u8 {}\ntrait P {}\n" + box +
                "trait P in Box<type T> if Number in T {}\ntrait P in Box<type U> if !(Number in U) {}\n"
                "bool numbers = P in Box<u8>; bool others = P in Box<u16>;")
    verify(executable, disjoint)
    overlap = trait + box + "trait P<T> in Box<type T> {}\ntrait P<u8> in Box<type T> {}\n"
    verify(executable, overlap)
    verify(executable, overlap + "bool conflict = P<u8> in Box<u8>;", "P<u8> in Box<u8>",
           "type.duplicate-implementation")
    reject_duplicate(*alias, shipped_std=True)
    verify(executable, disjoint, shipped_std=True)


def check_object_size_uses(executable: Path) -> None:
    big = "type Big { public u8[9223372036854775807usize] data; public u8 b; }\n"
    for program, marker in (
        ("Big* run(Big* p) => p + 1;", "p + 1"),
        ("Big* run(Big* p) => 1 + p;", "1 + p"),
        ("void run(Big* p) { Big*! q = p; q += 1; }", "q += 1"),
        ("isize run(Big* p) => p - p;", "p - p"),
        ("Big* run(Big* p) => &p[1];", "p[1]"),
        ("Big[] run(Big* p) => p[0..2];", "p[0..2]"),
        ("u8 run(Big* p) => p->b;", "p->b"),
        ("u8 run(Big* p) => (*p).b;", "(*p).b"),
        ("Big* run(Big[] s) => &s[1];", "s[1]"),
        ("void run(Big[] s) { for auto item in s {} }", "s {}"),
        ("void run(~Big value) {}", "~Big"),
        ("usize bytes = Big:type:size;", "size;"),
    ):
        verify(executable, big + program, marker, "type.layout-size", stage="mir")
    padded = "type Big { public u64 flag; public u8[9223372036854775799usize] data; }\n"
    verify(executable, padded + "Big* run(Big* p) => p + 1;", "p + 1", "type.layout-size", stage="mir")
    verify(executable, big + "Big* keep(Big* p) => &*p; void* erase(Big* p) => p as void*; "
           "Big* recover(void* p) => p as Big*;\n"
           "i32 main() { u64 n = 1; void* raw = &n as void*; return if (erase(keep(recover(raw))) == raw) 0 else 1; }", stage="ir")


def check_trait_condition_cycles(executable: Path) -> None:
    self_cycle = "trait A { u8 a(self) => 1; }\ntrait A in type T[] if A in T[] {}\n"
    mutual = "trait A {}\ntrait B {}\ntrait A in type T[] if B in T[] {}\ntrait B in type T[] if A in T[] {}\n"
    for prefix, program, marker in (
        (self_cycle, "bool test = A in u8[];", "A in u8[]"),
        (self_cycle, "void accept<A T>() {}\nvoid use() { accept<u8[]>(); }", "accept<u8[]>()"),
        (self_cycle, "type Need<A T> {}\nvoid use(Need<u8[]> x) {}", "<u8[]>"),
        (mutual, "void accept<A T>() {}\nvoid use() { accept<u8[]>(); }", "accept<u8[]>()"),
        (self_cycle, "A* up(u8[] x) => &x as A*;", "&x as A*"),
        (self_cycle, "u8 call(u8[] x) => x.a();", "a();"),
    ):
        verify(executable, prefix + program, marker, "type.trait-condition-cycle", stage="mir")
    verify(executable, "trait Show {}\ntrait Show in u8 {}\ntype Box<type T> {}\n"
           "trait Show in Box<type T> if Show in T {}\n"
           "void use<Show T>() {}\nvoid run() { use<Box<Box<u8>>>(); }", stage="mir")
    verify(executable, "trait A {}\ntrait A in type T[] if false && (A in T[]) {}\n"
           "bool test = A in u8[];", stage="mir")


def check_independent_implementation_conditions(executable: Path) -> None:
    constraint = "trait Other {}\n"
    trait = "trait N { u8 name(self); }\n"
    box = "type Box<type T> {}\n"
    invalid_members = " { u8 name(self) => true; u8 extra(self) => 0; }"
    for stage in ("types", "mir"):
        for declaration, target, concrete in (
            ("", "type T[]", "u8[]"),
            (box, "Box<type T>", "Box<u8>"),
        ):
            condition = f"trait N in {target} if Other in u8"
            for tail in ("", f"\nbool ok = N in {concrete};\nvoid assert_absent() if !ok {{}}"):
                absent = constraint + trait + declaration + condition
                verify(executable, absent + " {}" + tail, stage=stage)
                verify(executable, absent + " { u16 name(self) => 1; }" + tail, stage=stage)
                verify(executable, absent + invalid_members + tail, stage=stage)
            available = constraint + "trait Other in u8 {}\n" + trait + declaration + condition + " {}"
            for tail in ("", f"\nbool ok = N in {concrete};"):
                verify(executable, available + tail, f"N in {target}", "type.trait-required", stage=stage)
        cycle = constraint + "trait Other in u8 if Other in u8 {}\n" + trait
        verify(executable, cycle + "trait N in type T[] if false && (Other in u8) {}\nbool ok = N in u8[];",
               stage=stage)
        failed = cycle + "trait N in type T[] if Other in u8 {}"
        verify(executable, failed, "Other in u8", "type.trait-condition-cycle", stage=stage)
        verify(executable, failed + "\nbool ok = N in u8[];", "N in u8[]", "type.trait-condition-cycle", stage=stage)

    condition = "trait N in Box<type T> if Other in u8"
    membership = "\nbool ok = N in Box<u8>;"
    verify(executable, constraint + trait + box + condition + invalid_members + membership + "\nvoid assert_absent() if !ok {}",
           stage="mir", shipped_std=True)
    verify(executable, constraint + "trait Other in u8 {}\n" + trait + box + condition + " {}" + membership,
           "N in Box<type T>", "type.trait-required", stage="mir", shipped_std=True)


def check_noreturn_field_aliases(executable: Path) -> None:
    issue = "type.noreturn-attribute"
    callback = ("type Callback<type R> = R(u8);\ntype B<type R> { Callback<R> callback; }\n"
                "void f(B<^> x) {}")
    distinct = "type A<type T> = T[];\ntype C<type T> = T*;\ntype B<type T> { A<T> a; C<T> c; }\nvoid f(B<^> x) {}"

    def check_distinct(stage: str, *, shipped_std: bool = False) -> None:
        output = run(executable, "--emit", stage, "--literal-code", distinct, shipped_std=shipped_std)
        errors = [(path, line, column, kind) for path, line, column, _, _, kind in diagnostics(output)]
        check(sorted(errors) == [("<literal-code>", 1, 18, issue), ("<literal-code>", 2, 18, issue)], output.stderr.decode())
        notes = [line for line in output.stderr.decode().splitlines() if line.startswith("note: Instantiated here")]
        check(notes == ["note: Instantiated here at <literal-code>:4:9."] * 2, output.stderr.decode())

    for stage in ("types", "mir"):
        for written in ("T[]", "T[2]", "T*", "T?", "T!"):
            alias = f"type A<type T> = {written};\n"
            record = alias + "type B<type T> { A<T> b; }\n"
            for applied in ("B<^>", "B<^>*"):
                verify(executable, record + f"void f({applied} x) {{}}", written, issue,
                       stage=stage, previous="<^>")
            ordinary = "u8*" if written == "T?" else "u8"
            verify(executable, record + f"void f(B<{ordinary}> x) {{}}", stage=stage)
            verify(executable, alias + "type Bad = A<^>;", written, issue, stage=stage)
        verify(executable, "type B<type T> { T[] b; }\nvoid f(B<^> x) {}", "<^>", issue, stage=stage)
        verify(executable, callback, stage=stage)
        check_distinct(stage)
    verify(executable, callback, stage="mir", shipped_std=True)
    check_distinct("mir", shipped_std=True)


def check_nested_layouts(executable: Path) -> None:
    growing = "type Node<type T> { public Node<T[2]> v; }\nvoid f(Node<u8> x) {}"
    verify(executable, growing, "<u8>", "type.layout-cycle", stage="mir")
    verify(executable, "type Node { Node child; }", "child", "type.recursive-layout", stage="mir")
    verify(executable, "enum Maybe<type T> { Some(T), None }\ntype Foo { public Maybe<u8> x; }\n"
           "void f() { if Maybe<Foo>:type:size == 3 {} else { missing(); } }", stage="mir")


def check_nested_implementation_patterns(executable: Path) -> None:
    declarations = "trait N {}\ntype Box<type T> {}\ntype Arr<type T, usize S> {}\n"

    def matching(pattern: str, applied: str, unrelated: str) -> str:
        return declarations + (f"trait N in {pattern} {{}}\nvoid check() if (N in {applied}) && !(N in {unrelated}) {{}}"
                               "\nvoid force_check() { check(); }")

    sized = ("Arr<type T, usize S>[usize K]", "Arr<u8, 2>[3]", "Box<u8>[3]")
    for pattern, applied, unrelated in (
        ("Box<type T>[]", "Box<u8>[]", "u8[]"),
        ("Box<type T>*", "Box<u8>*", "u8*"),
        ("Box<Box<type T>>", "Box<Box<u8>>", "Box<u8>"),
        ("Box<type T[]>", "Box<u8[]>", "Box<u8>"),
        sized,
    ):
        verify(executable, matching(pattern, applied, unrelated), stage="mir")
        source = declarations + f"trait N in {pattern} {{}}\ntrait N in {pattern.replace('type T', 'type U')} {{}}"
        verify(executable, source, "N in", "type.duplicate-implementation",
               previous=f"trait N in {pattern} {{}}")
    verify(executable, declarations + "trait N in Box<type T>* { u8 extra(self) => 1; }", "extra", "type.trait-member")
    verify(executable, declarations + "trait N in Box<type T[]> { u8 extra(self) => 1; }", "extra", "type.trait-member")
    verify(executable, "trait N { u8 name(self); }\ntype Box<type T> {}\n"
           "trait N in Box<Box<type T>> { u8 name(self) => missing(); }", "missing", "type.unknown-name")
    ignores = declarations + "type Ignores<type T> = Box<u8>;\ntrait N in Ignores<type T>[] {}"
    verify(executable, ignores, "Ignores<type T>[]", "type.trait-target-parameter")
    verify(executable, matching(*sized), stage="mir", shipped_std=True)
    verify(executable, ignores, "Ignores<type T>[]", "type.trait-target-parameter", shipped_std=True)


def check_generic_implementation_modules(executable: Path, directory: Path) -> None:
    trait = write(directory, "a.aoo", "module a; export trait N {}")
    nominal = write(directory, "b.aoo", "module b; import a:N;\ntrait N in type T* {}\nexport type Box<type T> {}")
    misplaced = write(directory, "c.aoo", "module c; import a:N; import b:Box;\ntrait N in Box<type T> {}\n"
                      "void touch(Box<u8>* a, Box<u16>* b) {}")
    good_nominal = write(directory, "good-b.aoo", "module b; export type Box<type T> {}\nimport a:N;\ntrait N in Box<type T> {}")
    good_client = write(directory, "good-c.aoo", "module c; import a:N; import b:Box;\nvoid check() if N in Box<u8> {}\n"
                        "void force_check() { check(); }")
    def check_misplaced(*sources: Path, shipped_std: bool = False) -> None:
        result = run(executable, "--emit", "types", *sources, shipped_std=shipped_std)
        errors = sorted((Path(path).name, line, column, code) for path, line, column, _, _, code in diagnostics(result))
        check(errors == [("b.aoo", 2, 7, "type.trait-module"), ("c.aoo", 2, 7, "type.trait-module")], result.stderr.decode())

    def check_local(*, shipped_std: bool = False) -> None:
        good = run(executable, "--emit", "mir", trait, good_nominal, good_client, shipped_std=shipped_std)
        check(not diagnostics(good), good.stderr.decode())

    check_misplaced(trait, nominal, misplaced)
    check_misplaced(misplaced, nominal, trait)
    check_local()
    check_misplaced(trait, nominal, misplaced, shipped_std=True)
    check_local(shipped_std=True)


def check_generic_trait_fields(executable: Path) -> None:
    trait = "trait D { u8 z; }\n"
    dependent = "type A<type T> { public T z; trait D {} }"
    enum_implementation = "enum A<type T> { Item }\ntrait D in A<type T> {}"
    enum_use = "\nbool value = D in A<u8>;"
    for implementation, uses in (
        ("type A<type T> { trait D {} }", "\nvoid f(A<u8> a, A<u16> b) {}"),
        ("type A<type T> { public u16 z; trait D {} }", "\nvoid f(A<u8> a, A<u16> b) {}"),
        ("trait D in type T[] {}", "\nbool value = D in u8[];"),
        (enum_implementation, enum_use),
    ):
        marker = "D {}" if "D {}" in implementation else implementation[implementation.rindex("D in"):]
        for tail in ("", uses):
            verify(executable, trait + implementation + tail, marker, "type.trait-field")
    verify(executable, trait + dependent + "\nvoid f(A<u16> a) {}", "D {}", "type.trait-field")
    for tail in ("", "\nvoid f(A<u8> a) {}"):
        verify(executable, trait + dependent + tail)
    disabled = trait + "trait Off {}\ntrait D in type T[] if Off in u8 {}"
    verify(executable, disabled)
    verify(executable, trait + enum_implementation + enum_use, "D in A<type T> {}", "type.trait-field", shipped_std=True)
    verify(executable, disabled, shipped_std=True)


def check_runtime_compiler_modifiers(executable: Path) -> None:
    warning = "parse.ignored-compiler-identifier"
    malformed = "#vendor:x u32 q = 5 5;"
    ignored = ("#vendor:x", "warning", warning)
    parse_error = (" 5;", "error", "parse.expected-token")
    unknown = ("nope", "error", "type.unknown-name")
    unavailable = ("#vendor:y", "error", "type.compiler-item")
    global_bool = "bool! gm = true;\n"
    tag = "enum E as u8 { Off, On }\n"
    globals_ = (global_bool + "type Flag { public bool b; }\nFlag! gp = {b = true};\nbool[1]! ga = [true];\n"
                + tag + "E! e = E:On;\n")
    use = "\nvoid use() { f<u8>(false); }"

    def expect(source: str, stage: str, *messages: tuple[str, str, str], shipped_std: bool = False) -> None:
        expect_messages(executable, source, stage, shipped_std, *messages)

    control = tag + "void f<type T>(bool b) { if (T == u8 && E:enum:tag_of(E:On) == 1) { nope(); } }"

    for stage in ("types", "mir"):
        for tail in ("", use):
            for body, messages in (("nope();", (unknown,)), (malformed, (ignored, parse_error)),
                                   ("#vendor:x u32 q = 5;", (ignored,))):
                for statement in (f"if b {{ {body} }}", f"if false && b {{ {body} }}", f"if true || b {{}} else {{ {body} }}"):
                    expect(f"void f<type T>(bool b) {{ {statement} }}" + tail, stage, *messages)
            for setup, condition in (
                ("", "gm"), ("", "!gm"), ("", "gm == true"),
                ("", "gp.b"), ("", "ga[0]"), ("bool k = gm; ", "k"),
                ("", "(if (b) true else false)"), ("", "T:type:is_array && gm"),
                ("", "T == u8 && ([] bool() => true)()"), ("", "T == u8 && E:enum:tag_of(e) == 1"),
            ):
                f = f"void f<type T>(bool b) {{ {setup}if {condition} {{ nope(); }} }}"
                expect(globals_ + f + tail, stage, unknown)
            expect(control + tail, stage, *((unknown,) if tail else ()))
            expect(global_bool + f"void f<type T>(bool b) {{ if gm {{ {malformed} }} }}" + tail,
                   stage, ignored, parse_error)
            expect(global_bool + "void f<type T>(bool b) { if gm { u32 q = #vendor:y; } }" + tail,
                   stage, unavailable)
    expect(control, "mir", shipped_std=True)
    expect(globals_ + "void f<type T>(bool b) { bool k = gm; if k { nope(); } }" + use, "mir", unknown, shipped_std=True)


def check_dependent_branch_inputs(executable: Path) -> None:
    trait = "trait N {}\ntrait N in u8 {}\n"
    for preparation, condition in (
        ("", "T == u8"), ("", "N in T"), ("", "T:type:size == 1"),
        ("bool k = T == u8; ", "k"), ("", "(if (true) (T == u8) else b)"),
    ):
        source = trait + f"void f<type T>(bool b) {{ {preparation}if {condition} {{ nope(); }} }}"
        verify(executable, source, stage="mir")
        verify(executable, source + "\nvoid use() { f<u16>(true); }", stage="mir")
        verify(executable, source + "\nvoid use() { f<u8>(true); }", "nope", "type.unknown-name", stage="mir")
    no = "void f<type T>(bool b) { if false && T == u8 { #vendor:x u32 q = 5 5; } }"
    for tail in ("", "\nvoid use() { f<u8>(false); }"):
        output = run(executable, "--emit", "mir", "--literal-code", no + tail)
        check(not diagnostics(output) and all(item[7] != "parse.ignored-compiler-identifier"
                                               for item, _ in diagnostic_messages(output)), output.stderr.decode())
    verify(executable, "trait N {}\nvoid f<type T>() { if N in u8 { nope(); } }", stage="mir")
    verify(executable, "void f<type T>(bool b) { if (if (true) false else b) { nope(); } }", stage="mir")
    for condition in ("if false && (if (T == u8) b else false)",
                      "bool k = if (T == u8) b else false; if false && k"):
        source = f"void f<type T>(bool b) {{ {condition} {{ nope(); }} }}"
        verify(executable, source + "\nvoid use() { f<u16>(true); }", stage="mir")
        for tail, expected in (("", []), ("\nvoid use() { f<u8>(true); }", ["type.unknown-name"])):
            output = run(executable, "--emit", "mir", "--literal-code", source + tail)
            diagnostics(output)
            check([item[7] for item, _ in diagnostic_messages(output)] == expected, output.stderr.decode())
    for declaration, instance in (
        ("void f<type T>() if T == u8 { nope(); }", "void use() { f<u8>(); }"),
        ("type A<type T> if T == u8 { public void f(self) { nope(); } }", "void use(A<u8> x) { x.f(); }"),
    ):
        verify(executable, declaration, stage="mir")
        verify(executable, declaration + "\n" + instance, "nope", "type.unknown-name", stage="mir")


def check_runtime_path_branches(executable: Path) -> None:
    source = """enum K { A, B }
trait Tr { K kd(self); u8 num(self); }
void path<Tr T>(T t) { match (Tr in T):kd(t) { A { missing(); } else {} }; }
void sum<Tr T>(T t) { match Tr:num(t) + 1 { 0 { missing(); } else {} }; }
void local<Tr T>(T t) { K k = (Tr in T):kd(t); match k { A { missing(); } else {} }; }
void branch<Tr T>(T t) { if Tr:num(t) == 0 { missing(); } }
void typed<type T>(T t) { match T:num(t) { 0 { missing(); } else {} }; }
"""
    implementation = """type Receiver {
    public u8 num(self) => 1;
    trait Tr { K kd(self) => A; u8 num(self) => 1; }
}
"""
    calls = "void use(Receiver t) { path(t); sum(t); local(t); branch(t); typed(t); }"
    expected = [(number, line.index("missing") + 1, "type.unknown-name")
                for number, line in enumerate(source.splitlines(), 1) if "missing" in line]
    for use in ("", implementation + calls):
        result = run(executable, "--emit", "mir", "--literal-code", source + use)
        actual = sorted((line, column, code) for _, line, column, _, _, code in diagnostics(result))
        check(result.returncode == 1 and actual == expected, result.stderr.decode())

    accepted = """void deferred<type T>() { match T:V(3) { A { missing(); } else {} }; }
u8 valid<type T>(T t) => match T:num(t) { 1 => 8; else => 9; };
u8 use(Receiver t) => valid(t);
"""
    result = run(executable, "--emit", "mir", "--literal-code", "\n".join(source.splitlines()[:2]) + "\n" + implementation + accepted)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def check_generic_binding_conditions(executable: Path) -> None:
    declarations = ("enum Op<type T> { Has(T), Not }\n"
                    "type Pair<type T> { public T a,b; }\n"
                    "T rt<type T>(T x) => x;\n")
    destructuring = ("Pair<T>", "auto [x,y] = p; BODY", "x")
    cases = (
        ("T[]", "for auto x in p { BODY }", "x"),
        ("Op<T>", "match p { Has(x) { BODY } Not {} };", "x"),
        ("T*?", "if auto x = p { BODY }", "*x"),
        ("T*?", "for auto x = p { BODY }", "*x"),
        ("T", "auto x = rt(p); BODY", "x"),
        destructuring,
    )
    bad = "#vendor:x u32 q = 5 5;"
    unknown = ("nope", "error", "type.unknown-name")
    ignored = ("#vendor:x", "warning", "parse.ignored-compiler-identifier")
    syntax = (" 5;", "error", "parse.expected-token")
    unreachable = ("nope();", "warning", "flow.unreachable")

    def expect(source: str, *messages: tuple[str, str, str], shipped_std: bool = False) -> None:
        expect_messages(executable, source, "mir", shipped_std, *messages)

    def definition(written: str, body: str) -> str:
        return declarations + f"void f<type T>({written} p) {{ {body} }}"

    def caller(written: str, instance: str) -> str:
        return f"\nvoid use({written.replace('T', instance)} p) {{ f<{instance}>(p); }}"

    for written, body, operand in cases:
        function = definition(written, body)
        for instance in (None, "u8", "u32"):
            tail = "" if instance is None else caller(written, instance)
            reflected = f"({operand}):type:size" if operand != "x" else "x:type:size"
            for condition in (f"type({operand}) == u32", f"({reflected} == 4)"):
                branch = f"if {condition} {{ nope(); }}"
                expect(function.replace("BODY", branch) + tail, *((unknown,) if instance == "u32" else ()))
                malformed = function.replace("BODY", branch.replace("nope();", bad)) + tail
                messages = (ignored, syntax) if instance == "u32" else ()
                expect(malformed, *messages)
                if written == "Op<T>":
                    expect_messages(executable, malformed, "types", False, *messages)
            for condition in (f"false && {operand} > 1", f"{operand} > 1 || T == u8", f"T == u8 && {operand} > 1"):
                expect(function.replace("BODY", f"if {condition} {{ nope(); }}") + tail, unknown)
            expect(function.replace("BODY", f"if false && {operand} > 1 {{ {bad} }}") + tail, ignored, syntax)

    for tail in ("", "\nvoid use() { f<u8>(); }"):
        known = "u16 rt() => 1;\nvoid f<type T>() { auto k = rt(); if QUERY { nope(); } }" + tail
        for query in ("type(k) == u32", "k:type:size == 4"):
            expect(known.replace("QUERY", query), unreachable)
        expect(known.replace("QUERY", "false && k > 1"), unknown)
        intact = ("type Flag { public bool on; }\n"
                  "void f<type T>() { Flag a = Flag {on = false}; if QUERY {} if a.on { nope(); } }") + tail
        for query in ("type(a) == Flag", "a:type:size == 1"):
            expect(intact.replace("QUERY", query), unreachable)

    for declaration, tail in (
        ("enum M { A(u8), B }\nvoid f<type T>(M m) { if false && (match m { A(x) => true; B => false; }) { nope(); } }",
         "\nvoid use(M m) { f<u8>(m); }"),
        ("enum O { Ok(u8), else: Bad }\nvoid f<type T>(~O o) { u8 k = o else 0; if false && k > 1 { nope(); } }",
         "\nvoid use(~O o) { f<u8>(~o); }"),
        ("type Gate { public bool open; bool op if(self) => self.open; }\nGate gate = Gate {open = false};\n"
         "void f<type T>() { if false && gate && T == u8 { nope(); } }", "\nvoid use() { f<u8>(); }"),
        ("type Num { public u8 a; u8 op+(self, u8 right) => self.a + right; }\nNum n = {a = 1};\n"
         "void f<type T>() { if false && n + 1 == 2 { nope(); } }", "\nvoid use() { f<u8>(); }"),
        ("type Num { public u8 a; bool op==(self, Num other) => self.a == other.a; }\nNum n = {a = 1};\n"
         "void f<type T>() { if false && n == n { nope(); } }", "\nvoid use() { f<u8>(); }"),
        ('u8[] s = "a";\nvoid f<type T>() { if false && s[0] > 1 { nope(); } }', "\nvoid use() { f<u8>(); }"),
    ):
        expect(declaration, unknown)
        expect(declaration + tail, unknown)
    expect("u8[1] a = [1];\nvoid f<type T>() { if false && a[0] > 1 { nope(); } }", unreachable)

    for source, skipped, selected in (
        ("void f<usize... Ns>() { for auto n in Ns { if n == 2 { nope(); } } }", "f<1, 3>()", "f<2>()"),
        ("void f<type... Ts>() { for type U in Ts { if U == u32 { nope(); } } }", "f<u8>()", "f<u32>()"),
        ("type P<type T> { public T field; }\ntype Q<type T> { public T zz; }\n"
         "void f<type T>() { for auto h in T:type:fields { if h:name == \"zz\" { nope(); } } }",
         "f<P<u8>>()", "f<Q<u8>>()"),
    ):
        expect(source)
        expect(source + f"\nvoid use() {{ {skipped}; }}")
        expect(source + f"\nvoid use() {{ {selected}; }}", unknown)
        expect(source.replace("nope();", bad) + f"\nvoid use() {{ {skipped}; }}")

    expect("void f<type... Ts>() { for type U in Ts { if U == u32 { ping(); } } }\n"
           "void ping() {}\nvoid use() { f<u8, u32>(); }")

    mutable_payload = ("enum E<type T> { Some(T), None }\n"
                       "void f<type T>(E<T>! e, T y) { match e! { Some(x) { x = y; } None {} }; }")
    expect(mutable_payload)
    expect(mutable_payload + "\nvoid use(E<u8>! e) { f<u8>(e!, 1); }")
    expect(mutable_payload.replace("match e!", "match e"), ("x = y", "error", "own.immutable"))

    gate = ("type Gate { public bool open; bool op if(self) => self.open; }\n"
            "void f<type T, T V>() { auto x = V; if false && x { nope(); } }")
    expect(gate)
    expect(gate + "\nvoid use() { f<bool, false>(); }")
    expect(gate + "\nvoid use() { f<Gate, (Gate {open = false})>(); }", unknown)
    expect("void f<type T>() { bool x = T == u8; if false && x { nope(); } }", unreachable)
    expect("void f<type T>() { if false && T:type:is_array { nope(); } }", unreachable)
    written, body, operand = destructuring
    selected = definition(written, body).replace("BODY", f"if type({operand}) == u32 {{ nope(); }}")
    expect(selected + caller(written, "u8"), shipped_std=True)
    expect(selected + caller(written, "u32"), unknown, shipped_std=True)


def check_independent_runtime_declaration_conditions(executable: Path) -> None:
    diagnostic = ("if gm", "error", "type.declaration-condition")
    method = ("type A<type T> { public void m(self) if gm {} }",
              "void use(A<u8> a, A<u16> b) { a.m(); b.m(); }")
    for declaration, tail in (
        ("void f<type T>() if gm {}", "void use() { f<u8>(); f<u16>(); }"),
        ("void f<type T>() if gm && T == u8 {}", "void use() { f<u8>(); f<u16>(); }"),
        ("void f<type T>() if T == u8 && gm {}", "void use() { f<u8>(); f<u16>(); }"),
        ("type A<type T> if gm {}", "void use(A<u8> a, A<u16> b) {}"),
        method,
        ("enum A<type T> if gm { One }", "void use(A<u8> a, A<u16> b) {}"),
    ):
        source = "bool! gm = true;\n" + declaration
        marker = ("if T" if "if T" in declaration else diagnostic[0], *diagnostic[1:])
        expect_messages(executable, source, "types", False, marker)
        expect_messages(executable, source + "\n" + tail, "mir", False, marker)
        legal_tail = tail.replace("f<u16>();", "f<u8>();") if "T == u8" in declaration else tail
        verify(executable, source.replace("bool!", "bool") + "\n" + legal_tail, stage="mir")
    source = "bool! gm = true;\n" + "\n".join(method)
    expect_messages(executable, source, "mir", True, diagnostic)
    verify(executable, source.replace("bool!", "bool"), stage="mir", shipped_std=True)


def check_nested_implementation_packs(executable: Path) -> None:
    types = "type Box<type T> {}\ntype Tu<type... Ts> {}\ntype Tv<type A, type... Ts> {}\ntype Data<usize... Ns> {}\n"
    bounded = ("Tu<u8, type... Ts, u16>", "Tu<u8, u16>", "Tu<u8, u32, u16>", "Tu<u16, u8>")
    targets = (
        ("Tu<type... Ts>[]", "Tu<>[]", "Tu<u16, u8>[]", "Tu<u8>"),
        ("Box<Tu<type... Ts>>", "Box<Tu<>>", "Box<Tu<u16, u8>>", "Box<u8>"),
        ("Tv<type A, type... Ts>*", "Tv<u8>*", "Tv<u8, u16, u32>*", "Tv<u8, u16>"),
        ("Tv<u8, type... Ts>", "Tv<u8>", "Tv<u8, u16>", "Tv<u16>"),
        ("Box<Data<usize... Ns>>", "Box<Data<>>", "Box<Data<2, 3>>", "Box<Tu<u8>>"),
        bounded,
    )
    declarations = types + "trait N {}\n"

    def matching(target: str, empty: str, selected: str, excluded: str) -> str:
        return (declarations + f"trait N in {target} {{}}"
                f"\nvoid assert_matches() if (N in {empty}) && (N in {selected}) && !(N in {excluded}) {{}}"
                "\nvoid use() { assert_matches(); }")

    def reject_duplicate(impl: str, *, shipped_std: bool = False) -> None:
        renamed = impl.replace("Ts", "Us").replace("Ns", "Ms").replace("type A", "type B")
        verify(executable, declarations + impl + "\n" + renamed, "N in", "type.duplicate-implementation",
               previous=impl, shipped_std=shipped_std)

    for target, empty, selected, excluded in targets:
        impl = f"trait N in {target} {{}}"
        verify(executable, matching(target, empty, selected, excluded), stage="mir")
        reject_duplicate(impl)
        required = types + "trait N { usize count(self); }\n"
        verify(executable, required + impl, "N in", "type.trait-required")
        verify(executable, required + f"trait N in {target} {{ usize count(self) => nope(); }}",
               "nope", "type.unknown-name")
    for target, selected in (("Tu<type... Ts>", "Tu<u8, u16>"), ("Tv<type A, type... Ts>", "Tv<u8>")):
        verify(executable, types + f"trait N {{}}\ntrait N in {target} {{}}\nvoid check() if N in {selected} {{}}\n"
               "void use() { check(); }", stage="mir")
    for target in ("[]u8(type T)", "u8(type T)", "type T..u8"):
        verify(executable, types + f"trait N {{}}\ntrait N in {target} {{}}", "type T", "type.trait-target-parameter")
    verify(executable, matching(*bounded), stage="mir", shipped_std=True)
    reject_duplicate(f"trait N in {bounded[0]} {{}}", shipped_std=True)


def check_trait_field_instance_sites(executable: Path) -> None:
    source = "trait D { u8 z; }\ntype A<type T> { public T z; trait D {} }\nvoid f(A<u16> x, A<u32> y) {}"
    output = run(executable, "--emit", "mir", "--literal-code", source)
    errors = diagnostics(output)
    start = source.index("D {}") - source.index("\n")
    check([(line, column, code) for _, line, column, _, _, code in errors] == [(2, start, "type.trait-field")] * 2,
          output.stderr.decode())
    notes = [line for line in output.stderr.decode().splitlines() if line.startswith("note: Instantiated here")]
    check(sorted(notes) == ["note: Instantiated here at <literal-code>:3:19.", "note: Instantiated here at <literal-code>:3:9."],
          output.stderr.decode())


def check_independent_definition_names(executable: Path) -> None:
    for stage in ("types", "mir"):
        for expression in ("#vendor:y", "#arith:wraping(1)", "#target:osx"):
            marker = expression.split("(")[0]
            for declaration in ("void f<type T>() { auto a = VALUE; }", "type X<type T> { void f(self) { auto a = VALUE; } }"):
                verify(executable, declaration.replace("VALUE", expression), marker, "type.compiler-item", stage=stage)
        for declaration in ("void f<type T>() if missing {}", "void f<type T>() if missing {}\nvoid g() { f<u8>(); }",
                            "type Q<type T> if missing {}", "trait X { u8 a(self) if missing; }"):
            verify(executable, declaration, "missing", "type.unknown-name", stage=stage)
        verify(executable, "void f(u8 n) if n > 0 {}", "if n", "type.declaration-condition", stage=stage)
        verify(executable, "void f<type T>() { if T == u8 { auto a = #vendor:y; } }", stage=stage)


def check_query_failures_in_declaration_conditions(executable: Path) -> None:
    cycle = "type X<type T> {}\ntrait A {}\ntrait A in X<type T> if !(A in X<T>) {}\n"
    repeated = "trait B {}\ntrait A {}\ntrait A in type T[] if true {}\ntrait A in type U[] if true {}\n"
    for stage in ("types", "mir"):
        verify(executable, cycle + "void h<type T>(T x) if A in T {}\nvoid f(X<u8> x) { h(x); h(x); }",
               "A in T", "type.trait-condition-cycle", stage=stage)
        verify(executable, repeated + "void h<type T>(T x) if A in T {}\nvoid f(u8[] x) { h(x); }",
               "A in T", "type.duplicate-implementation", stage=stage)
        verify(executable, repeated + "trait B in type V[] if A in V[] {}\nvoid h<B T>(T x) {}\nvoid f(u8[] x) { h(x); }",
               "A in V[]", "type.duplicate-implementation", stage=stage)
        verify(executable, cycle + "void h<type T>(T x) if true || (A in T) {}\nvoid f(X<u8> x) { h(x); }", stage=stage)


def check_callable_expansion_deduction(executable: Path) -> None:
    source = "i32 invoke<type R, type... Ts>([]R(...Ts) f) => 42;\ni32 main() => invoke([] i32(u8 x) => x as i32);"
    verify(executable, source, "[] i32(u8", "type.mismatch", stage="mir")