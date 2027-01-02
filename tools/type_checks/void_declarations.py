"""Check written void storage and payloads that become void in an instance."""

from pathlib import Path

import check_process
from test_frontend import check, diagnostic_messages, run


PRELUDE = """void finish() {}
enum Perhaps<type T> { Some(T), else: None }
type V = void;
type Same<type T> = T;
type Always<type T> = void;
type Arr<type T> = T[4];
type Fn<type T> = void(T);
"""


def expect_cases(compiler: Path, cases: tuple[tuple[str, int, str], ...]) -> None:
    failures = []
    for source, line, code in cases:
        result = run(compiler, "--emit", "types", "--literal-code", PRELUDE + source)
        expected = [(PRELUDE.count("\n") + line, "error", code)]
        actual = [(int(match[2]), match[6], match[7]) for match, _ in diagnostic_messages(result)]
        if result.returncode != 1 or actual != expected:
            failures.append(f"{source}\nExpected {expected}.\n{result.stderr.decode()}")
    check(not failures, "\n".join(failures))


def written_void_declarations(compiler: Path) -> None:
    storage = "type.void-storage"
    parser = "parse.void-storage"
    iteration = "type.iteration-type"
    expect_cases(compiler, (
        ("void use() { void a = finish(); }", 1, parser),
        ("void use() { V a = finish(); }", 1, storage),
        ("void use() { type(finish()) a = finish(); }", 1, storage),
        ("void use() { auto value = finish(); type(value) copy = value; }", 1, storage),
        ("void use<type T>() { auto value = finish(); type(value) copy = value; }\n"
         "void invoke() { use<u8>(); }", 1, storage),
        ("void use() { Same<void> a = finish(); }", 1, storage),
        ("void use() { void! a = finish(); }", 1, storage),
        ("void use() { V! a = finish(); }", 1, storage),
        ("V g = void;", 1, storage),
        ("type Box { public V value; }", 1, storage),
        ("type Box { public type(finish()) value; }", 1, storage),
        ("type Box<type T> { public Always<T> value; }\nvoid use(Box<u8> value) {}", 1, storage),
        ("trait Require { void value; }", 1, parser),
        ("trait Require { V value; }", 1, storage),
        ("void use(V value) {}", 1, storage),
        ("void use(~V value) {}", 1, storage),
        ("void use() { auto work = [] void(V v) {}; }", 1, storage),
        ("type Callable = void(void);", 1, parser),
        ("type Callable = []void(void);", 1, parser),
        ("type Callable = void(V);", 1, storage),
        ("type Callable = []void(V);", 1, storage),
        ("type Callback<type T> = []void(T); type Bad = Callback<void>;", 1, storage),
        ("void use() { auto work = [void v = finish()] void() {}; }", 1, storage),
        ("void use() { auto work = [V v = finish()] void() {}; }", 1, storage),
        ("enum Choice { A(V), B }", 1, storage),
        ("enum Choice<type T> { A(Always<T>), B }\nvoid use(Choice<u8> value) {}", 1, storage),
        ("type Four = void[4];", 1, parser),
        ("type Four = V[4];", 1, storage),
        ("void use(V[4]* ptr) {}", 1, storage),
        ("void use(Perhaps<void> s) { if (V x = s) {} }", 1, storage),
        ("i32 use(Perhaps<void> s) { V x = s else return 1; return 0; }", 1, storage),
        ("void use(Perhaps<void> s) { for V x = s {} }", 1, storage),
        ("void~>void ticks() { yield; } void use() { for void t in ticks() {} }", 1, iteration),
        ("void~>void ticks() { yield; } void use() { for V t in ticks() {} }", 1, iteration),
        ("void use<type T>(T~>void s) {\n    for Always<T> x in s {}\n}\n"
         "void invoke(void~>void s) { use<void>(s); }", 2, iteration),
        ("void use<type T>(T value) {\n    Always<T> extra = finish();\n}\n"
         "void invoke() { use<void>(finish()); use<u8>(1); }", 2, storage),
        ("trait Put<type T> { void put(self, ~T x); }\n"
         "type Box { trait Put<void> { void put(self, ~V x) {} } }", 2, storage),
    ))
    literal = PRELUDE + ("trait Put<type T> { void put(self, ~T x); }\n"
                         "type Box { trait Put<void> { void put(self, ~void x) {} } }")
    result = run(compiler, "--emit", "types", "--literal-code", literal)
    check([match[7] for match, _ in diagnostic_messages(result)] == [parser, "type.trait-signature"], result.stderr.decode())

    positions = (
        ("TYPE value = finish();", storage),
        ("auto work = [TYPE value = finish()] void() {};", storage),
        ("type Array = TYPE[4];", storage),
        ("type Callable = void(TYPE);", storage),
        ("auto work = [] void(TYPE value) {};", storage),
        ("if (TYPE value = s) {}", storage),
        ("TYPE value = s else return;", storage),
        ("for (TYPE value in ticks()) {}", iteration),
    )
    expect_cases(compiler, tuple(
        ("void~>void ticks() { yield; }\n" + header + " {\n    " + place.replace("TYPE", written) + "\n}\n" + calls, 3, code)
        for written, header, calls in (
            ("Always<T>", "void bad<type T>(Perhaps<void> s)", "void invoke(Perhaps<void> s) { bad<u8>(s); }"),
            ("Same<void>", "void bad(Perhaps<void> s)", ""),
            ("([]void()):type:ReturnType", "void bad(Perhaps<void> s)", ""),
        )
        for place, code in positions
    ) + (
        ("void~>void ticks() { yield; } void bad() { for auto item in ticks() {} }", 1, iteration),
        ("type Bad = Arr<void>;", 1, storage),
        ("type Nested<type T> = Arr<T>;\ntype Bad = Nested<void>;", 2, storage),
        ("void bad(Perhaps<void> s) { void value = s else return; }", 1, parser),
    ))
    for head in ("if (void value = s)", "for void value = s"):
        source = PRELUDE + f"void bad(Perhaps<void> s) {{\n    {head} {{}}\n}}"
        result = run(compiler, "--emit", "types", "--literal-code", source)
        issues = diagnostic_messages(result)
        expected = [(PRELUDE.count("\n") + 2, storage)]
        check(result.returncode == 1 and [(int(match[2]), match[7]) for match, _ in issues] == expected
              and "help: Use `match`" in issues[0][1], result.stderr.decode())
    for application in ("Arr<void>", "Fn<void>"):
        result = run(compiler, "--emit", "types", "--literal-code", PRELUDE + f"type Bad = {application};")
        issues = [(int(match[2]), int(match[3]), match[7]) for match, _ in diagnostic_messages(result)]
        check(result.returncode == 1 and issues == [(PRELUDE.count("\n") + 1, 12, storage)], result.stderr.decode())


def dependent_void_declarations(compiler: Path) -> None:
    source = PRELUDE + """type Slot<type T> { public Same<T> value; }
type NestedArr<type T> = Arr<T>;
type ArraySlot<type T> = Slot<T[4]>;
type Callback<type T> = []void(Same<T>);
type ArrayCapture<type T> = [T[4]]void();
void consume<type T>(~T value) {}
void store<type T>(T value, Slot<T> slot, ~(T~>void) stream) {
    type Local = T;
    T direct = dup value;
    T! writable = dup value;
    Same<T> alias = dup value;
    Local local = dup value;
    type(value) reflected = dup value;
    T[2]:type:ElementType element = dup value;
    T[4] array = [dup value; 4];
    Arr<T> aliasArray = [dup value; 4];
    type LocalArr = NestedArr<T>;
    LocalArr nested = [dup value; 4];
    type LocalSlot = ArraySlot<T>;
    type LocalCapture = ArrayCapture<T>;
    LocalSlot arraySlot = {value = nested};
    Callback<T> callback = [] void(T x) {};
    auto field = dup slot.value;
    auto work = [Same<T> capture = dup value] void() {};
    reflectArray<Arr<T>>(array, value);
    for Local item in stream { consume<T>(item); }
}
void controls(~Perhaps<void> success, V* ptr, V[] slice, [void]void() cb, V~>V iter) {
    auto a = finish();
    auto unwrapped = success else return;
    auto work = [auto capture = finish()] void() {};
}
void reflectArray<type T>(T value, T:type:ElementType item) {
    type Item = T:type:ElementType;
    Item element = dup item;
}
void reflectMembers<type T>(T value) {
    for auto member in T:type:fields {
        member:Type element = dup value.(member);
    }
}
V output() => finish();
u8~>void bytes() { yield 1; }
void~>void ticks() { yield; }
void invoke() {
    Slot<void> empty = {};
    Slot<u8> filled = {value = 1};
    store<void>(finish(), empty, ticks());
    store<u8>(1, filled, bytes());
    reflectMembers<Slot<void>>(empty);
    reflectMembers<Slot<u8>>(filled);
    reflectArray<u8[1]>([1], 1);
}
"""
    result = run(compiler, "--emit", "mir", "--literal-code", source)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    positions = (
        "{ TYPE valueCopy = dup value; }",
        "{ auto work = [TYPE captured = dup value] void() {}; }",
        "{ TYPE[2] array = [dup value; 2]; }",
        "{ type Callable = void(TYPE); }",
        "{ auto work = [] void(TYPE parameter) {}; }",
        "{ if (TYPE payload = dup success) {} }",
        "{ TYPE payload = dup success else return; }",
        "{ for (TYPE element in stream) {} }",
        "{ type Callable = Fn<TYPE>; }",
        "{ type Array = Arr<TYPE>; }",
    )
    common = PRELUDE + """type Holder<type T> { public T item; }
type Pair<type T, type U> { public T first; public U second; }
enum Choice<type T> { Item(T) }
void~>void ticks() { yield; }
u8~>void bytes() { yield 1; }
"""
    cases = (
        ("F:type:ReturnType", "type F", "void()", "u8()", "{}"),
        ("F:type:ReturnType", "type F", "[]void()", "[]u8()", "{}"),
        ("F:type:ReturnType", "type F", "u8~>void", "u8~>u8", "{}"),
        ("F:type:YieldType", "type F", "void~>void", "u8~>void", "{}"),
        ("Same<F:type:ReturnType>", "type F", "void()", "u8()", "{}"),
        ("([]U()):type:ReturnType", "", "", "", "{}"),
        ("(U~>u8):type:YieldType", "", "", "", "{}"),
        ("R", "type F", "void()", "u8()", "type R = F:type:ReturnType; {}"),
        ("Ts[0]", "type... Ts", "void", "u8", "{}"),
        ("variant:PayloadType", "type E", "Choice<void>", "Choice<u8>", "for auto variant in E:enum:variants { {} }"),
        ("Payload", "type E", "Choice<void>", "Choice<u8>",
         "for auto variant in E:enum:variants { type Payload = variant:PayloadType; {} }"),
        ("argument:Type", "type T", "Holder<void>", "Holder<u8>", "for auto argument in T:type:args { {} }"),
        ("capture:Type", "type T", "[void]void()", "[u8]void()", "for auto capture in T:type:captures { {} }"),
        ("field:Type", "", "", "", "for auto field in type(holder):type:fields { {} }"),
        ("Mapped", "type T", "Pair<u8, void>", "Pair<u8, u8>", "type Mapped = T:type:args[1]:Type; {}"),
    )
    failures = []
    for written, parameters, empty, byte, wrap in cases:
        params = f", {parameters}" if parameters else ""
        empty = f", {empty}" if empty else ""
        byte = f", {byte}" if byte else ""
        body = "\n".join(place.replace("TYPE", written) for place in positions)
        body = wrap.replace("{}", body)
        source = common + f"""
void exercise<type U{params}>(U value, Perhaps<U> success, ~(U~>void) stream, Holder<U> holder) {{
{body}
}}
void invoke() {{
    exercise<void{empty}>(finish(), Some(finish()), ticks(), {{}});
    exercise<u8{byte}>(1, Some(1), bytes(), {{item = 1}});
}}
"""
        result = run(compiler, "--emit", "mir", "--literal-code", source)
        if result.returncode != 0 or result.stderr:
            failures.append(f"{written} with {params or 'U'}\n{result.stderr.decode()}")
    check(not failures, "\n".join(failures))

    other_positions = common + """void accepts<type F>(F:type:ReturnType value) {}
type Record<type F> { public F:type:ReturnType value; }
enum Payload<type F> { Value(F:type:ReturnType) }
void unwrap<type S>(~S source) {
    if (auto value = source) {}
}
void bindingSources<type F>(F fn) {
    auto value = fn();
    type(value) copied = value;
    F:type:ReturnType declared = fn();
    type R = type(declared);
    R aliased = declared;
}
void bindingCaptures<type F>(F fn) {
    auto work = [F:type:ReturnType stored = fn()] void() { type(stored) local = stored; };
}
void invoke() {
    accepts<void()>(finish());
    accepts<u8()>(1);
    Record<void()> empty = {};
    Record<u8()> byte = {value = 1};
    Payload<void()> noPayload = Value;
    Payload<u8()> hasPayload = Value(1);
    unwrap<Perhaps<void>>(Some(finish()));
    unwrap<Perhaps<u8>>(Some(1));
    bindingSources(finish);
    bindingSources([] u8() => 1);
    bindingCaptures(finish);
    bindingCaptures([] u8() => 1);
}
"""
    result = run(compiler, "--emit", "mir", "--literal-code", other_positions)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())


def void_conditional_unwrap(compiler: Path) -> None:
    expect_cases(compiler, (
        ("void use(Perhaps<void> s) { if (auto x = s) {} }", 1, "type.unwrap-binding"),
        ("void use<type T>(Perhaps<void> s) {\n    if (auto x = s) {}\n}\n"
         "void invoke(Perhaps<void> s) { use<u8>(s); }", 2, "type.unwrap-binding"),
        ("void use<type T>(Perhaps<Always<T>> s) {\n    if (auto x = s) {}\n}\n"
         "void invoke(Perhaps<void> s) { use<u8>(s); }", 2, "type.unwrap-binding"),
        ("enum Status { Ready, else: Failed }\nvoid use(Status s) { if (auto x = s) {} }", 2, "type.unwrap-binding"),
    ))
    source = PRELUDE + """void consume<type T>(T value) {}
u32 branch<type T>(~Perhaps<T> s) => if (auto x = s) 1 else 0;
void mutate<type T>(~Perhaps<T> s) {
    if (auto! x = s) consume<T>(x);
}
type Box<type T> {
    public Perhaps<T> stored;
    public u32 probe(self) => if (auto x = dup self.stored) 1 else 0;
}
void invoke() {
    branch<u8>(Some(1)); branch<void>(Some(finish()));
    mutate<u8>(Some(1)); mutate<void>(Some(finish()));
    Box<u8> a = {stored = Some(1)};
    Box<void> b = {stored = Some(finish())};
    a.probe(); b.probe();
}
"""
    result = run(compiler, "--emit", "mir", "--literal-code", source)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    explicit = PRELUDE + """T get<type T>(~Perhaps<T> s, ~T fallback) {
    if (T    x = s) { return x; }
    return fallback;
}
void invoke() { get<u8>(Some(1), 0); get<void>(Some(finish()), finish()); }
"""
    inferred = explicit.replace("T    x", "auto x")
    concrete = run(compiler, "--emit", "mir", "--literal-code", explicit)
    deduced = run(compiler, "--emit", "mir", "--literal-code", inferred)
    check(concrete.returncode == deduced.returncode == 0 and not concrete.stderr and not deduced.stderr,
          (concrete.stderr.decode(), deduced.stderr.decode()))
    check(concrete.stdout == deduced.stdout, "The inferred and explicit binding types produce different MIR.")


def void_unwrap_runtime(compiler: Path, root: Path) -> None:
    source = PRELUDE + """T get<type T>(~Perhaps<T> s, ~T fallback, u32! selected) {
    if (auto x = s) {
        selected += 1;
        return x;
    }
    return fallback;
}
T~>void twice<type T>(~T first, ~T second) {
    yield first;
    yield second;
}
u32 count<type T>(~(T~>void) step) {
    u32! n = 0;
    if (auto first = step()) {
        n += 1;
    } else return 100;
    for auto x = step() { n += 1; }
    return n;
}
u32! helloCalls = 0;
void hello() => helloCalls++;
u8 answer() => 42;
F:type:ReturnType call<type F>(F fn) {
    F:type:ReturnType result = fn();
    return result;
}
u32 drain<type I>(~I first, ~I second) {
    u32! n = 0;
    for I:type:YieldType x in first { n += 1; }
    for auto y in second { n += 1; }
    return n;
}
Ts[0] packFirst<type... Ts>(Ts[0] value) {
    Ts[0] item = value;
    return item;
}
i32 main() {
    u32! selected = 0;
    u32 found = get<u32>(Some(42), 0, selected!);
    u32 missing = get<u32>(None, 9, selected!);
    get<void>(Some(finish()), finish(), selected!);
    get<void>(None, finish(), selected!);
    if selected != 2u32 || found != 42u32 || missing != 9u32 { return 1; }
    if count<u32>(twice<u32>(1, 2)) != 2u32 { return 2; }
    if count<void>(twice<void>(finish(), finish())) != 2u32 { return 3; }
    call(hello);
    if (helloCalls != 1 || call(answer) != 42) return 4;
    if (drain(twice<void>(finish(), finish()), twice<void>(finish(), finish())) != 4u32) return 5;
    if (drain(twice<u8>(1, 2), twice<u8>(3, 4)) != 4u32) return 6;
    packFirst<void>(call(hello));
    if (helloCalls != 2 || packFirst<u8>(42) != 42) return 7;
    return 0;
}
"""
    image = root / "unwrap.exe"
    mir = root / "unwrap.mir"
    result = run(compiler, "--emit", f"mir={mir}", "--emit", f"exe={image}", "--literal-code", source, shipped_std=True)
    check(result.returncode == 0 and not result.stderr and mir.is_file(), result.stderr.decode())
    executed = check_process.run([image], cwd=root, capture_output=True, timeout=20, check=False)
    check(executed.returncode == 0, repr(executed))