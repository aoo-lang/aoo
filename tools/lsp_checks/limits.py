from __future__ import annotations

from pathlib import Path

from instantiation_cases import COUNT, COUNTER, DEPTH, addressed_global_guards, limited_cases, stress_cases
from test_frontend import check
from test_parser import (
    ALIAS_DEFAULT_DEPTH,
    CONDITION_DEPTH,
    DEFAULT_DEPTH,
    NESTING_DIAGNOSTIC,
    NESTING_LIMIT,
    TYPE_CONDITION_DEPTH,
    TYPE_DEFAULT_DEPTH,
    WRONG_TYPE,
)

from .client import Message, server


def type_depth(compiler: Path, root: Path) -> None:
    path = root / "depth.aoo"
    field = "type B<type T> { public B<T*>* up; }"
    use = "void use(B<u8>* b) {}"
    code = f"module demo;\n{field}\n{use}"
    with server(compiler, root) as client:
        client.open(path, code)
        items = client.diagnostics(path)
        check(len(items) == 1 and items[0]["code"] == "type.instantiation-depth" and items[0]["severity"] == 1,
              repr(items))
        check(items[0]["range"]["start"] == {"line": 1, "character": field.index("up")}, repr(items))
        answer = client.request("textDocument/definition", textDocument={"uri": path.as_uri()},
                                position={"line": 2, "character": use.index("B")})
        check(answer and answer["uri"] == path.as_uri() and
              answer["range"]["start"] == {"line": 1, "character": field.index("B")}, repr(answer))
        client.edit(path, 2, code.replace("B<T*>", "B<T>"))
        check(not client.diagnostics(path, 2), "depth diagnostic survived a corrected field")


def instantiation_limits(compiler: Path, root: Path) -> None:
    path = root / "instantiations.aoo"
    prefix = "void alive() {}\nvoid probe() { alive(); }\n"
    cases = [(source, 3, DEPTH) for source in limited_cases().values()]
    cases += [(COUNTER + "u64 x = count<300>;", 256, DEPTH), *stress_cases()]
    for source, depth, code in cases:
        args = [path.name, "--no-std", "--instantiation-depth", "1", "--instantiation-depth", str(depth)]
        programs: list[Message] = [{"name": "limits", "arguments": args}]
        with server(compiler, root, programs) as client:
            if code == COUNT:
                client.timeout = 240
            client.open(path, prefix + source)
            items = client.diagnostics(path)
            check([d["code"] for d in items] == [code], f"{source[:100]}: {items}")
            info = client.request("aoo/programs", uri=path.as_uri(), forRun=True)
            options = info["arguments"]
            flag = "--instantiation-depth"
            check(options.count(flag) == 1 and options[options.index(flag) + 1] == str(depth), repr(info))
            answer = client.request("textDocument/definition", textDocument={"uri": path.as_uri()},
                                    position={"line": 1, "character": 15})
            check(answer and answer["range"]["start"] == {"line": 0, "character": 5}, repr(answer))
            client.edit(path, 2, prefix)
            check(not client.diagnostics(path, 2), f"diagnostic survived correction: {source[:100]}")
    guards = 4
    program: Message = {"name": "addressed-globals", "arguments": [path.name, "--no-std", "--instantiation-depth", "3"]}
    with server(compiler, root, [program]) as client:
        client.open(path, addressed_global_guards(guards))
        items = client.diagnostics(path)
        check([(d["code"], d["severity"]) for d in items] == [("flow.unreachable", 2)] * guards, repr(items))
    with server(compiler, root) as client:
        client.open(path, COUNTER + "u64 x = count<300>;")
        items = client.diagnostics(path)
        check(len(items) == 1 and items[0]["code"] == DEPTH and "256" in items[0]["message"], repr(items))
        client.edit(path, 2, COUNTER + "u64 x = count<200>;")
        check(not client.diagnostics(path, 2), "default depth was not applied")


def nesting_recovery(compiler: Path, root: Path) -> None:
    path = root / "nesting.aoo"
    program: Message = {"name": "nesting", "arguments": [path.name, "--no-std"]}
    for case in (DEFAULT_DEPTH, CONDITION_DEPTH, TYPE_CONDITION_DEPTH, TYPE_DEFAULT_DEPTH, ALIAS_DEFAULT_DEPTH):
        invalid = case.source(NESTING_LIMIT + 1) + WRONG_TYPE
        valid = case.source(NESTING_LIMIT) + WRONG_TYPE
        row, column = case.failure_site()
        path.write_bytes(invalid.encode())
        with server(compiler, root, [program]) as client:
            client.open(path, invalid)
            actual = client.diagnostics(path)
            expected = [
                ("parse.nesting-depth", row - 1, column - 1),
                ("type.mismatch", invalid.count("\n"), 11),
            ]
            for version, text in ((1, invalid), (2, valid)):
                if version == 2:
                    client.edit(path, version, text)
                    actual = client.diagnostics(path, version)
                    expected = expected[1:]
                observed = [(d["code"], d["range"]["start"]["line"], d["range"]["start"]["character"]) for d in actual]
                check(observed == expected and all(d["severity"] == 1 for d in actual), repr(actual))
                if version == 1:
                    check(actual[0]["message"] == NESTING_DIAGNOSTIC and actual[0]["range"]["end"] == {
                        "line": row - 1, "character": column,
                    }, repr(actual))