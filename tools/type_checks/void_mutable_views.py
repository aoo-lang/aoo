from pathlib import Path

from test_frontend import check, diagnostics, run


def check_void_mutable_views(executable: Path) -> None:
    functions = "void borrow<type T>(T x) {} void grant<type T>(T! x) {} "
    cases = (
        ("T x = a; grant<T>(x!);", "own.immutable"),
        ("T! x = a; borrow<T>(x!);", "own.view-marker"),
        ("T! x = a; grant<T>(x);", "own.view-marker"),
    )
    slices = (
        ("items[0] = value;", "own.immutable"),
        ("for auto! x in items { x = value; }", "own.loop-grant"),
    )
    for element, value in (("void", "void"), ("u8", "1")):
        for body, code in cases:
            source = functions + f"void test<type T>(~T a) {{ {body} }} void probe() {{ test<{element}>({value}); }}"
            result = run(executable, "--emit", "mir", "--literal-code", source)
            check([row[-1] for row in diagnostics(result)] == [code], result.stderr.decode())
        for body, code in slices:
            source = (f"void test<type T>(T[] items, T value) {{ {body} }} "
                      f"void probe({element}[] items) {{ test<{element}>(items, {value}); }}")
            result = run(executable, "--emit", "mir", "--literal-code", source)
            check([row[-1] for row in diagnostics(result)] == [code], result.stderr.decode())