from pathlib import Path
import re

from test_frontend import check, diagnostic_messages, diagnostics, run


UNREACHABLE_BREAK_PICK = """u16 pick(bool flag) {
    auto value = if (flag) {
        return 1;
        break 13u16;
    }
    else 49u8;
    u16* witness = &value;
    return value;
}"""


def check_unreachable_break_values(executable: Path) -> None:
    cases = (
        (UNREACHABLE_BREAK_PICK, []),
        ("""void f(bool a) {
    return;
    auto k = if (a) { break 13u16; } else 49u8;
    u16* witness = &k;
}""", []),
        ("""void f(bool a) {
    return;
    bool k = (if (a) { break 13u16; } else 49u8) == 3u16;
    bool* witness = &k;
}""", []),
        ("""u16 f(u8 n) {
    auto k = match n { 0 { return 1; break 13u16; } 1 => 3u8; else { return 2; } };
    u16* witness = &k;
    return k;
}""", []),
        ("""u16 f(bool a) {
    auto k = if (a) { return 1; break (if (a) { break 13u16; } else 49u8); } else 3u8;
    u16* witness = &k;
    return k;
}""", []),
        ("""u8 f(bool a) {
    auto k = if (a) {
        return 1;
        break true;
    } else 49u8;
    return 0;
}""", [(2, "type.branch-value")]),
        ("""u8 f(bool a) {
    auto k = if (a) { break true; } else 49u8;
    return 0;
}""", [(2, "type.branch-value")]),
        ("""u8 f(bool a) {
    auto k = if (a) { return 1; break 13u8; } else 49u8;
    u8* witness = &k;
    return k;
}""", []),
        ("""void f(bool a) {
    return;
    u16 k = if (a) { break 13u16; } else 49u8;
    u16* witness = &k;
}""", []),
        ("""u8 f(bool a) {
    return 1;
    u8 k = if (a) {
        break 13u16;
    } else 49u8;
}""", [(4, "type.mismatch")]),
        ("""u8 leave(bool a) {
    auto k = if (a) { return 1; break 13u16; } else { return 2; };
}""", []),
        ("""u8 leave(u8 n) {
    auto k = match n { 0 { return 1; break 13u16; } else { return 2; } };
}""", []),
        ("""u8 leave() {
    auto k = match 0u8 { 0 { return 1; break 13u16; } else => false; };
}""", []),
        ("""u16 f<usize N>(bool a) {
    auto k = if (a) { return 1; break 13u16; } else 49u8;
    u16* witness = &k;
    return k + (N as u16);
}
u16 first() => f<0>(false);
u16 second() => f<1>(false);""", []),
        ("""u16 f<usize N>(bool a) {
    auto k = match N {
        0 { if (a) break 49u8; return 1; break 13u16; }
        else => 3u16;
    };
    u16* witness = &k;
    return k;
}
u16 first() => f<0>(false);
u16 second() => f<1>(false);""", []),
    )
    for source, expected in cases:
        result = run(executable, "--emit", "types", "--literal-code", source)
        actual = [(row[1], row[-1]) for row in diagnostics(result)]
        check(actual == expected, f"{source}\n{result.stderr.decode()}")


def check_recursive_type_arguments(executable: Path) -> None:
    chain = """type Chain<type A, type... Ts> {
    public A head;
    public Chain<...Ts>*? next;
}"""
    two_fields = chain.replace("\n}", "\n    public Chain<...Ts>*? prev;\n}")
    tree = """enum Tree<type A, type... Ts> {
    Node(Tree<...Ts>*), Leaf
}"""
    for definition, name, arguments in (
        (chain, "Chain", ("u8",)),
        (chain, "Chain", ("u8, u16",)),
        (chain, "Chain", ("u8, u16, u32",)),
        (two_fields, "Chain", ("u8, u16",)),
        (tree, "Tree", ("u8, u16, u32",)),
        (chain, "Chain", ("u8, u16, u32", "u8, u16")),
        (chain, "Chain", ("u8, u16", "u8, u16, u32")),
    ):
        uses = "\n".join(f"    {name}<{args}>*? item{i} = void;" for i, args in enumerate(arguments))
        source = f"{definition}\ni32 main() {{\n{uses}\n    return 0;\n}}"
        result = run(executable, "--emit", "types", "--literal-code", source)
        expected = [(i, line.index("<...Ts>") + 1, "type.deduction-missing")
                    for i, line in enumerate(definition.splitlines(), 1) if "<...Ts>" in line]
        actual = [(row[1], row[2], row[-1]) for row in diagnostics(result)]
        check(sorted(actual) == expected, result.stderr.decode())
        notes = [match.groups() for line in result.stderr.decode().splitlines()
                 if (match := re.fullmatch(r"note: Instantiated here at <literal-code>:(\d+):(\d+)\.", line))]
        check(notes == [(str(definition.count("\n") + 3), str(uses.index("<") + 1))] * len(expected),
              result.stderr.decode())

    function = """type Required<type H, type... Ts> {}
void use<type T, type... Ts>() { Required<...Ts>*? value = void; }
void entry() {
    use<u8>();
    use<u16>();
}"""
    result = run(executable, "--emit", "types", "--literal-code", function)
    check([(row[1], row[-1]) for row in diagnostics(result)] == [(2, "type.deduction-missing")] * 2,
          result.stderr.decode())
    contexts = [message.splitlines()[1] for match, message in diagnostic_messages(result) if match[6] == "error"]
    check(contexts == ["In `use<u8>`.", "In `use<u16>`."], result.stderr.decode())