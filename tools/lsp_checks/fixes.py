from __future__ import annotations

from pathlib import Path
from typing import Any

from test_frontend import check

from .client import Message, server, units, compare


def named_argument_fixes(compiler: Path, root: Path) -> None:
    path = root / "named arguments.aoo"
    document = {"uri": path.as_uri()}
    line = "    /* 😺 */ f<T = i64>(fe = vr as i64, flag = vr == 20);"
    code = ("void f<type T>(~T fe, bool flag) {}\ni32 main() {\n    i32 vr = 20;\n"
            + line + "\n    return 0;\n}")
    path.write_text(code, encoding="utf-8")
    with server(compiler, root) as client:
        check(client.capabilities["codeActionProvider"]["codeActionKinds"] == ["quickfix"], repr(client.capabilities))
        client.open(path, code)
        issues = client.diagnostics(path)
        compare(compiler, path, issues)
        check(len(issues) == 3 and all(d["code"] == "parse.named-argument-separator"
              and d["message"] == "Named arguments use `:=` instead of `=`." for d in issues), repr(issues))

        def actions(span: Message, diagnostics: list[Message], **context: Any) -> list[Message]:
            return client.request("textDocument/codeAction", textDocument=document, range=span,
                                  context={"diagnostics": diagnostics, **context})

        def pos(index: int) -> Message:
            return {"line": 3, "character": units(line[:index])}

        indexes = [line.index("=", line.index(name)) for name in ("T ", "fe ", "flag ")]
        whole = {"start": pos(0), "end": pos(len(line))}
        check(len(actions(whole, issues, only=["quickfix"])) == 3, repr(issues))
        check(not actions(whole, issues, only=["refactor"]), "ignored action filter")
        check(not actions(whole, [{**issues[0], "source": "other"}]), "accepted another source")
        check(not actions({"start": pos(0), "end": pos(1)}, issues), "ignored requested range")
        check(not actions(issues[0]["range"], issues[1:]), "ignored diagnostic context")

        client.edit(path, 2, code + "\n")
        current = client.diagnostics(path, 2)
        check(not actions(whole, issues), "accepted stale diagnostics")
        edits = []
        for index, issue in zip(indexes, current, strict=True):
            span = {"start": pos(index), "end": pos(index + 1)}
            check(issue["range"] == span, repr(issue))
            action, = actions({"start": pos(index), "end": pos(index)}, current)
            check(action["kind"] == "quickfix" and action["isPreferred"] and action["title"] == "Replace `=` with `:=`"
                  and action["diagnostics"] == [issue], repr(action))
            change, = action["edit"]["documentChanges"]
            check(change["textDocument"] == {**document, "version": 2}, repr(change))
            edit, = change["edits"]
            check(edit == {"range": span, "newText": ":="}, repr(edit))
            edits.append((index, edit["newText"]))
        fixed = line
        for index, replacement in reversed(edits):
            fixed = fixed[:index] + replacement + fixed[index + 1:]
        client.edit(path, 3, code.replace(line, fixed) + "\n")
        check(not actions(whole, current), "retained stale fixes on edit")
        check(not (remaining := client.diagnostics(path, 3)), repr(remaining))
        check(not actions(whole, current), "retained stale fixes after analysis")


def label_separator_fixes(compiler: Path, root: Path) -> None:
    path = root / "label_fixes.aoo"
    document = {"uri": path.as_uri()}
    program = {"name": "labels", "arguments": ["--no-std", path.name]}
    with server(compiler, root, [program]) as client:
        version = 0
        for prefix, gap, suffix in (
            ("/* 😺 */ 'outer", " ", "for { break 'outer; }"),
            ("'named", "\t  ", "match tag { 1 { break 'named; } else {} };"),
            ("u8 n = 'found", " \r\n  ", "if (flag) { break 'found 4; } else 1;"),
            ("'block", " /* preserve */ ", "for { break 'block; }"),
            ("'line", " // preserve\n  ", "for { break 'line; }"),
        ):
            code = f"void f(bool flag, u8 tag) {{\n{prefix}{gap}: {suffix}\n}}"
            version += 1
            if version == 1:
                client.open(path, code)
            else:
                client.edit(path, version, code)
            issue, = client.diagnostics(path, version)
            colon = {"line": 1 + gap.count("\n"), "character": units((prefix + gap).split("\n")[-1])}
            check(issue["code"] == "parse.label-adjacency" and issue["range"]["start"] == colon, repr(issue))
            actions = client.request("textDocument/codeAction", textDocument=document, range=issue["range"],
                                     context={"diagnostics": [issue], "only": ["quickfix"]})
            if not gap.isspace():
                check(not actions, "label fix would delete a comment")
                continue
            action, = actions
            check(action["isPreferred"] and action["title"] == "Remove whitespace before `:`", repr(action))
            change, = action["edit"]["documentChanges"]
            check(change["textDocument"] == {**document, "version": version}, repr(change))
            edit, = change["edits"]
            gap_range = {"start": {"line": 1, "character": units(prefix)}, "end": colon}
            check(edit == {"range": gap_range, "newText": ""}, repr(edit))
            version += 1
            client.edit(path, version, edit["newText"], edit["range"])
            check(not (remaining := client.diagnostics(path, version)), repr(remaining))