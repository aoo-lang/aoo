from __future__ import annotations

from pathlib import Path
from typing import Any

from test_frontend import check, diagnostic_messages, run

from .client import Message, server, units, compare


def formatted_brace_fixes(compiler: Path, root: Path) -> None:
    path = root / "formatted braces.aoo"
    document = {"uri": path.as_uri()}
    line = r'''    /* 😺 */ #error_if(false, f"\{{7}\} {{ok}}");'''
    code = "void f() {\n" + line + "\n}"
    path.write_text(code, encoding="utf-8")
    with server(compiler, root) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        compare(compiler, path, issues)
        check(len(issues) == 2, repr(issues))
        for version, (spelling, name) in enumerate(((r"\{", "opening"), (r"\}", "closing")), 1):
            issue, *rest = issues
            index = line.index(spelling)
            start = units(line[:index])
            span = {"start": {"line": 1, "character": start}, "end": {"line": 1, "character": start + 2}}
            replacement = spelling[1] * 2
            help_text = f"Write `{replacement}` for a literal {name} brace in a formatted string."
            check(issue["code"] == "lex.unknown-escape" and issue["range"] == span
                  and issue["message"] == "Unknown escape sequence.\nhelp: " + help_text, repr(issue))
            action, = client.request("textDocument/codeAction", textDocument=document, range=span,
                                     context={"diagnostics": [issue], "only": ["quickfix"]})
            check(action["isPreferred"] and action["title"] == f"Replace `{spelling}` with `{replacement}`", repr(action))
            change, = action["edit"]["documentChanges"]
            check(change == {"textDocument": {**document, "version": version},
                             "edits": [{"range": span, "newText": replacement}]}, repr(change))
            client.edit(path, version + 1, replacement, span)
            line = line[:index] + replacement + line[index + 2:]
            issues = client.diagnostics(path, version + 1)
            check(len(issues) == len(rest), repr(issues))

        for version, expression in enumerate((r'''"\{"''', r"'\}'", r'''f"{"\{"}"''', r'''f"\q"''', r'''fr"\{{}}"'''), 4):
            client.edit(path, version, f"void f() {{ #error_if(false, {expression}); }}")
            issues = client.diagnostics(path, version)
            if expression.startswith("fr"):
                check(not issues, repr(issues))
            else:
                issue, = issues
                check(issue["code"] == "lex.unknown-escape" and issue["message"] == "Unknown escape sequence.", repr(issue))
                check(not client.request("textDocument/codeAction", textDocument=document, range=issue["range"],
                                         context={"diagnostics": [issue]}), repr(issue))


def redundant_dup_fixes(compiler: Path, root: Path) -> None:
    path = root / "redundant dup.aoo"
    document = {"uri": path.as_uri()}
    code = '''type Task { public u8 id; }
type Protected { public Task task; ~self {} }
type Rows { public Task[2] items; }
type NoDup { dup = void; }
Rows makeRows() => Rows {items = [Task {id = 1}, Task {id = 2}]};
Protected makeProtected() => Protected {task = Task {id = 3}};
NoDup makeNoDup() => NoDup {};
Task makeTask() => Task {id = 4};
u8~>void yields() {
    u8 j = 3;
    yield j;
    yield dup j;
    yield dup dup dup dup dup dup dup j;
}
void f(usize i, Task* p, u8 a, u8 b) {
    Task x = dup (makeRows().items)[0 + 1];
    Task y = dup (makeRows().items)[i];
    Task z = dup (makeProtected().task);
    Task w = dup (*p);
    u8 protectedId = dup makeProtected().task.id;
    u8 dynamicId = dup (makeRows().items)[i].id;
    Task v = dup /* 😺 */ (dup makeTask());
    u8 sum = dup (a + b);
    u8 joined = a+dup+b;
}
T copy<type T>(T x) => dup dup x;
u8 generic<type T>() => dup 1;
void specializations() { copy(1u8); copy(1u32); }
'''
    expected = (
        ("dup dup dup dup dup dup dup j", "dup dup dup dup dup dup", "dup j"),
        ("dup (makeRows().items)[0 + 1]", "dup", "(makeRows().items)[0 + 1]"),
        ("dup /* 😺 */ (dup makeTask())", "dup /* 😺 */ (dup", "/* 😺 */ (makeTask())"),
        ("dup (a + b)", "dup", "(a + b)"),
        ("dup+b", "dup", " +b"),
        ("dup dup x", "dup", "dup x"),
        ("dup 1", "dup", "1"),
    )
    path.write_text(code, encoding="utf-8")
    with server(compiler, root, stdio=True) as client:
        client.open(path, code)
        issues = client.diagnostics(path)
        compare(compiler, path, issues)
        check(len(issues) == len(expected), repr(issues))
        lines = code.splitlines()
        edits: list[Message] = []
        for issue, (snippet, marked, _) in zip(issues, expected, strict=True):
            row, line = next((row, line) for row, line in enumerate(lines) if snippet in line)
            first = line.index(snippet)
            start, end = units(line[:first]), units(line[:first] + marked)
            span = {"start": {"line": row, "character": start}, "end": {"line": row, "character": end}}
            check(issue["severity"] == 2 and issue["code"] == "own.redundant-dup" and issue["range"] == span
                  and issue["message"] == "This `dup` is redundant because its operand is a prvalue.", repr(issue))
            action, = client.request("textDocument/codeAction", textDocument=document, range=span,
                                     context={"diagnostics": [issue], "only": ["quickfix"]})
            check(action["title"] == "Remove redundant `dup`" and action["isPreferred"], repr(action))
            change, = action["edit"]["documentChanges"]
            check(change["textDocument"] == {**document, "version": 1}, repr(change))
            edits.extend(change["edits"])

        for edit in reversed(edits):
            start, end = edit["range"]["start"], edit["range"]["end"]
            row = start["line"]
            check(row == end["line"], repr(edit))
            line = lines[row].encode("utf-16-le")
            first, last = 2 * start["character"], 2 * end["character"]
            lines[row] = (line[:first] + edit["newText"].encode("utf-16-le") + line[last:]).decode("utf-16-le")
        fixed = "\n".join(lines) + "\n"
        want = code
        for snippet, _, replacement in expected:
            want = want.replace(snippet, replacement, 1)
        check(fixed == want, fixed)
        client.edit(path, 2, fixed)
        check(not (remaining := client.diagnostics(path, 2)), repr(remaining))

        broken = fixed + '''
void errors() { NoDup a = dup makeNoDup(); auto b = dup missing; }
type Maybe<bool Block> { dup = void if Block; }
Maybe<Block> makeMaybe<bool Block>() => Maybe<Block> {};
Maybe<Block> genericDup<bool Block>() => dup makeMaybe<Block>();
void mixedInstances() { genericDup<false>(); genericDup<true>(); }
'''
        client.edit(path, 3, broken)
        issues = client.diagnostics(path, 3)
        check(any(issue["code"] == "own.disabled-dup" for issue in issues) and all(issue["severity"] == 1 for issue in issues), repr(issues))
        reported = diagnostic_messages(run(compiler, "--emit", "mir", "--literal-code", broken))
        check(reported and all(match[6] == "error" for match, _ in reported), repr(reported))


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