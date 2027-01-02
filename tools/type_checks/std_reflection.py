from pathlib import Path
from typing import NamedTuple

from test_backend import compile_command, compile_ok, invoke
from test_frontend import check, diagnostic_messages


class DisplayCase(NamedTuple):
    type_expression: str
    display: str
    diagnostic: str | None = None


DISPLAY_CASES = (
    DisplayCase("u8!", "u8!"),
    DisplayCase("u8!*?", "u8!*?"),
    DisplayCase("u8[4][]", "u8[4][]"),
    DisplayCase("Season*?[4]", "Season*?[4]"),
    DisplayCase("Array<Season*?>", "Array<Season*?>", "std:container:Array<Season*?>"),
    DisplayCase("Bytes", "Array<u8>", "std:container:Array<u8>"),
    DisplayCase("first:Token", "Token", "first:Token"),
    DisplayCase("second:Token", "Token", "second:Token"),
    DisplayCase("u8..u8", "u8..u8"),
    DisplayCase("u8..=u8", "u8..=u8"),
    DisplayCase("(u8..u8)[]", "(u8..u8)[]"),
    DisplayCase("u32~>void", "u32~>void"),
    DisplayCase("u32*~>^", "u32*~>^"),
    DisplayCase("(u32~>void)*", "(u32~>void)*"),
    DisplayCase("(u32~>void)!", "(u32~>void)!"),
    DisplayCase("(Digits~>NestedIterator)*?", "((u8..u8)~>(u16*~>void))*?"),
    DisplayCase("[u8]u8(~u8, u8!)", "[u8]u8(~u8, u8!)"),
    DisplayCase("[]^()", "[]^()"),
    DisplayCase("[](u8~>void)()", "[](u8~>void)()"),
    DisplayCase("u8(u8)*", "u8(u8)*"),
    DisplayCase("[u8, u16]u8(u8, u16)", "[u8, u16]u8(u8, u16)"),
    DisplayCase("[]u8()?(u16)*", "[]u8()?(u16)*"),
    DisplayCase("Named!*?", "Named!*?"),
    DisplayCase("(Named & Other)*", "...*", "(Named & Other)*"),
    DisplayCase("Family<u16>*", "Family<u16>*"),
    DisplayCase("Policy<Named>", "Policy<Named>"),
    DisplayCase("Policy<(Named & Other)>", "Policy<...>", "Policy<(Named & Other)>"),
    DisplayCase("Pack<>", "Pack", "Pack<>"),
    DisplayCase("Pack<u8, bool>", "Pack<u8, bool>"),
    DisplayCase("Num<3, true, -4>", "Num<3, true, -4>", "Num<3usize, true, -4i32>"),
    DisplayCase("Real<1.5, -2.25>", "Real<1.5, -2.25>", "Real<1.5f32, -2.25f64>"),
    DisplayCase("Quarter<Season:Q1>", "Quarter<Season:Q1>"),
    DisplayCase("Figure<Shape:Empty>", "Figure<Shape:Empty>"),
    DisplayCase("Figure<Shape:Circle(1.0)>", "Figure<Shape:Circle(...)>", "Figure<Shape:Circle(1.0)>"),
    DisplayCase('Words<"abc">', 'Words<"abc">', "Words<u8[3] [97, 98, 99]>"),
    DisplayCase(r'Words<"a\"c">', "Words<...>", "Words<u8[3] [97, 34, 99]>"),
    DisplayCase(r'Words<"a\\c">', "Words<...>", "Words<u8[3] [97, 92, 99]>"),
    DisplayCase(r'Words<"a\0c">', "Words<...>", "Words<u8[3] [97, 0, 99]>"),
    DisplayCase('Words<"éa">', "Words<...>", "Words<u8[3] [195, 169, 97]>"),
    DisplayCase("Wide<[1, 2]>", "Wide<...>", "Wide<u16[2] [1, 2]>"),
    DisplayCase("void", "void"),
)

DECLARATIONS = """import std:{container:Array, io:println, reflection:typeName};
import module first;
import module second;
type Bytes = Array<u8>;
type Digits = u8..u8;
type NestedIterator = u16*~>void;
enum Season { Q1, Q2 }
enum Shape { Empty, Circle(f64) }
trait Named {}
trait Other {}
trait Family<type T> {}
type Policy<trait Tr> {}
type Pack<type... Ts> {}
type Num<usize N, bool B, i32 I> {}
type Real<f32 F, f64 G> {}
type Quarter<Season Value> {}
type Figure<Shape Value> {}
type Words<u8[3] Text> {}
type Wide<u16[2] Values> {}
"""


def check_type_names(compiler: Path, root: Path) -> None:
    modules = []
    for name in ("first", "second"):
        source = root / f"{name}.aoo"
        source.write_text(f"module {name}; export type Token {{}}", encoding="utf-8")
        modules.append(source)

    aliases = "\n".join(f"type Sample{i} = {case.type_expression};" for i, case in enumerate(DISPLAY_CASES))
    statements = "\n".join(f"#error(Sample{i});" for i in range(len(DISPLAY_CASES)))
    diagnostic_source = DECLARATIONS + aliases + "\n" + statements
    result = compile_command(compiler, *modules, "--emit", "types", "--literal-code", diagnostic_source, cwd=root)
    actual = [(match[7], text) for match, text in diagnostic_messages(result)]
    expected = [("type.compiler-error", case.diagnostic or case.display) for case in DISPLAY_CASES]
    check(result.returncode == 1 and actual == expected, result.stderr.decode())

    statements = "\n".join(f"    println(typeName<{case.type_expression}>());" for case in DISPLAY_CASES)
    source = DECLARATIONS + f"i32 main() {{\n{statements}\n    return 0;\n}}"
    names = [case.display for case in DISPLAY_CASES]
    for flags in ((), ("-O2",)):
        image = root / "type-names.exe"
        compile_ok(compiler, root, *modules, "--literal-code", source, "-o", image, *flags, timeout=150)
        result = invoke(image, cwd=root)
        check(result.returncode == 0 and not result.stderr and result.stdout.decode().splitlines() == names,
              f"{flags}: {result.stdout.decode()}\n{result.stderr.decode()}")


def check_reflection_rejections(compiler: Path, root: Path) -> None:
    declarations = """import std:reflection:{hasPayload, variantFromName, variantFromTag, variantName};
enum Shape { Empty, Circle(f64) }
enum Overlay as void { Byte(u8) }
"""
    for expression, code, file in (
        ('variantFromName<Shape>("Empty")', "type.declaration-condition", "<literal-code>"),
        ("variantFromTag<Shape>(0)", "type.declaration-condition", "<literal-code>"),
        ("variantName(Overlay:Byte(0))", "type.declaration-condition", "<literal-code>"),
        ('variantFromName<Overlay>("Byte")', "type.declaration-condition", "<literal-code>"),
        ("variantFromTag<Overlay>(void)", "type.declaration-condition", "<literal-code>"),
        ("hasPayload<u8>", "type.enum-reflection", "reflection.aoo"),
    ):
        source = declarations + f"void call() {{ {expression}; }}"
        result = compile_command(compiler, "--emit", "types", "--literal-code", source, cwd=root)
        actual = [(Path(match[1]).name, match[6], match[7]) for match, _ in diagnostic_messages(result)]
        check(result.returncode == 1 and actual == [(file, "error", code)], result.stderr.decode())