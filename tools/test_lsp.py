"""Exercise the real stdio language server and compare its diagnostics with the CLI."""

from __future__ import annotations

import argparse
from collections.abc import Generator
from contextlib import contextmanager, nullcontext
import json
import os
import re
from pathlib import Path
from queue import Queue
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
from typing import Any, BinaryIO, cast

from instantiation_cases import COUNT, COUNTER, DEPTH, limited_cases, stress_cases
from test_frontend import ROOT, RunnerOptions, check, diagnostic_messages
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


Message = dict[str, Any]


def frames(stream: BinaryIO, inbox: Queue[Message | Exception]) -> None:
    try:
        while header := stream.readline():
            check(header.startswith(b"Content-Length: "), f"non-protocol stdout: {header!r}")
            check(stream.readline() == b"\r\n", "invalid frame separator")
            size = int(header.split(b":")[1])
            data = stream.read(size)
            check(len(data) == size, "short frame")
            inbox.put(json.loads(data))
        inbox.put(EOFError("server closed stdout"))
    except Exception as error:
        inbox.put(error)


class Client:
    def __init__(self, process: subprocess.Popen[bytes]):
        assert process.stdin and process.stdout
        self.channel = process.stdin
        self.inbox: Queue[Message | Exception] = Queue()
        self.timeout = 20
        self.next_id = 0
        self.pending: list[Message] = []
        self.capabilities: Message = {}
        Thread(target=frames, args=(process.stdout, self.inbox), daemon=True).start()

    def send(self, method: str, params: Message, request_id: str | None = None) -> None:
        payload: Message = {"jsonrpc": "2.0", "method": method, "params": params}
        if request_id:
            payload["id"] = request_id
        self.write(payload)

    def reply(self, request: Message) -> None:
        self.write({"jsonrpc": "2.0", "id": request["id"], "result": None})

    def write(self, payload: Message) -> None:
        data = json.dumps(payload, ensure_ascii=False).encode()
        header = f"Content-Length: {len(data)}\r\nContent-Type: application/vscode-jsonrpc; charset=utf-8\r\n\r\n"
        self.channel.write(header.encode() + data)
        self.channel.flush()

    def receive(self) -> Message:
        message = self.inbox.get(timeout=self.timeout)
        if isinstance(message, Exception):
            raise message
        check(message.get("jsonrpc") == "2.0" and "error" not in message, repr(message))
        check(message.get("method") in (None, "textDocument/publishDiagnostics", "workspace/inlayHint/refresh"), repr(message))
        return message

    def request(self, method: str, **params: Any) -> Any:
        self.next_id += 1
        request_id = f"aoo-{self.next_id}"
        self.send(method, params, request_id)
        while True:
            message = self.receive()
            if "id" in message:
                check(message["id"] == request_id, repr(message))
                return message["result"]
            self.pending.append(message["params"])

    def open(self, path: Path, text: str) -> None:
        language = "c" if path.suffix == ".h" else "aoo"
        self.send("textDocument/didOpen", {"textDocument": {
            "uri": path.as_uri(), "languageId": language, "version": 1, "text": text,
        }})

    def edit(self, path: Path, version: int, text: str, span: Message | None = None) -> None:
        change: Message = {"text": text}
        if span:
            change["range"] = span
        self.send("textDocument/didChange", {
            "textDocument": {"uri": path.as_uri(), "version": version}, "contentChanges": [change],
        })

    def close(self, path: Path) -> None:
        self.send("textDocument/didClose", {"textDocument": {"uri": path.as_uri()}})

    def diagnostics(self, path: Path, version: int | None = 1) -> list[Message]:
        uri = path.as_uri()
        while True:
            for i, packet in enumerate(self.pending):
                if packet["uri"] == uri:
                    self.pending.pop(i)
                    check(packet.get("version") == version, f"stale document version: {packet}")
                    return packet["diagnostics"]
            self.pending.append(self.receive()["params"])


@contextmanager
def server(compiler: Path, root: Path, programs: list[Message] | None = None, *,
           capabilities: Message | None = None, stdio: bool = False,
           log: Path | None = None) -> Generator[Client, None, None]:
    command = [compiler, "lsp", "--stdio"] if stdio else [compiler, "lsp"]
    with (log.open("wb") if log else nullcontext(subprocess.PIPE)) as stderr, subprocess.Popen(
        command, cwd=root, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr
    ) as process:
        try:
            client = Client(process)
            response = client.request("initialize", rootUri=root.as_uri(), capabilities=capabilities or {},
                                      initializationOptions={"programs": programs or [], "logLevel": "verbose" if log else "off"})
            client.capabilities = response["capabilities"]
            check(client.capabilities["positionEncoding"] == "utf-16", repr(response))
            client.send("initialized", {})
            yield client
            check(client.request("shutdown") is None, "missing shutdown response")
            client.send("exit", {})
            check(process.wait(timeout=10) == 0, f"exit {process.returncode}")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            if not log:
                assert process.stderr
                check(not (error := process.stderr.read()), f"unexpected stderr: {error!r}")


def units(text: str) -> int:
    return len(text.encode("utf-16-le")) // 2


def compare(compiler: Path, path: Path, actual: list[Message], *args: str, allow_other_files: bool = False) -> None:
    result = subprocess.run([compiler, "--emit", "mir", path, *args], capture_output=True, timeout=20, check=False)
    lines = path.read_text("utf-8-sig").split("\n")
    expected: list[tuple[object, ...]] = []
    issues = diagnostic_messages(result)
    for match, message in issues:
        if Path(match[1]) != path:
            check(allow_other_files, match[0])
            continue
        row, column = int(match[2]) - 1, int(match[3]) - 1
        expected.append((match[7], message, 1 if match[6] == "error" else 2, row, units(lines[row][:column])))
    check(result.returncode == int(any(match[6] == "error" for match, _ in issues)), str(result.returncode))
    values = [(d["code"], d["message"], d["severity"], d["range"]["start"]["line"], d["range"]["start"]["character"])
              for d in actual]
    check(expected == values, f"{path}: {expected!r} != {values!r}")


def subcommand(compiler: Path, root: Path) -> None:
    folder = root / "lsp"
    folder.mkdir()
    (folder / "main.aoo").write_bytes(b"i32 main() => 42;")
    for args in (["./lsp", "--emit", "types"], ["--emit", "types", "lsp"]):
        output = subprocess.run([compiler, *args, "--no-std"], cwd=root, capture_output=True, timeout=10, check=True)
        check(b"main.aoo" in output.stdout and not output.stderr, repr(output))
    for option in ("-h", "--help"):
        result = subprocess.run([compiler, "lsp", option], cwd=root, capture_output=True, timeout=10, check=True)
        help_text = result.stdout.decode()
        check(not result.stderr and help_text.splitlines()[0] == "Usage: aoo lsp [--stdio]", repr(result))
        check("OPTIONS:" in help_text and "-h, --help" in help_text and "for editors" in help_text, help_text)
        check("Accepted for compatibility. The language server always uses standard input and output, with or without this option."
              in " ".join(help_text.split()), help_text)
    with server(compiler, root, stdio=True) as client:
        check(client.capabilities["documentHighlightProvider"], repr(client.capabilities))
    for args in (["--emit", "types"], ["--stdio", "--stdio"], ["--help", "--stdio"]):
        invalid = subprocess.run([compiler, "lsp", *args], cwd=root, capture_output=True, timeout=10, check=False)
        check(invalid.returncode == 1 and not invalid.stdout
              and invalid.stderr.splitlines() == [b"Usage: aoo lsp [--stdio]"], repr(invalid))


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


def single_file(compiler: Path, root: Path) -> None:
    path = root / "源 #%.aoo"
    code = ("void* plain(void!* x) => x;\r\ni32 main() {\r\n"
            "    /* 😺中文 */ u8 a = 1; u8 a = 2; return missing;\r\n}")
    path.write_bytes(code.encode())
    with server(compiler, root) as client:
        client.channel.write(b"Content-Length: 1\r\n\r\n{")
        client.channel.flush()
        malformed = client.inbox.get(timeout=10)
        check(not isinstance(malformed, Exception) and malformed["error"]["code"] == -32700, repr(malformed))
        client.open(path, code)
        items = client.diagnostics(path)
        compare(compiler, path, items)
        shadowing = next(d for d in items if d["code"] == "resolve.shadowing")
        check("Previous binding" not in shadowing["message"] and str(path) not in shadowing["message"], repr(shadowing))
        check(shadowing["relatedInformation"][0]["message"] == "Previous binding", repr(shadowing))
        previous = shadowing["relatedInformation"][0]["location"]
        check(previous["uri"] == path.as_uri(), repr(previous))
        check(previous["range"]["start"]["character"] == units("    /* 😺中文 */ u8 "), repr(previous))
        check(any(d["severity"] == 2 for d in items), "warning missing")
        client.edit(path, 2, "i32 main(")
        client.edit(path, 3, "i32 main() => 42;")
        prefix = "i32 main() => /* 😺 */ "
        client.edit(path, 4, prefix + "bad;")
        client.edit(path, 3, "stale")
        items = client.diagnostics(path, 4)
        span = {"start": {"line": 0, "character": units(prefix)}, "end": {"line": 0, "character": units(prefix) + 3}}
        check(len(items) == 1 and items[0]["range"] == span, repr(items))
        client.edit(path, 5, "42", span)
        check(not client.diagnostics(path, 5), "unsaved fix was ignored")
        client.edit(path, 6, "i32 main() { i32 x = 42; ~x; return x; }")
        check([d["code"] for d in client.diagnostics(path, 6)] == ["own.use-void"], "missing MIR diagnostic")
        check(path.read_bytes() == code.encode(), "edited the disk file")
        client.close(path)
        check(not client.diagnostics(path, None), "diagnostics survived close")
        for example in ("trait_pointer", "parameters_and_pointers"):
            path = ROOT / "tests" / "examples" / f"{example}.aoo"
            client.open(path, path.read_bytes().decode())
            compare(compiler, path, client.diagnostics(path))
            client.close(path)
            check(not client.diagnostics(path, None), "diagnostics survived close")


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


def standard_library(compiler: Path) -> None:
    for name, module in (("io/print.aoo", "std:io"), ("mem.aoo", "std:mem"), ("std.aoo", "std")):
        relative = Path("std") / name
        path = ROOT / relative
        result = subprocess.run([compiler, "--emit", "types", relative], cwd=ROOT, capture_output=True, timeout=20)
        check(result.returncode == 0 and result.stdout and not result.stderr, f"{path}: {result.stderr.decode()}")
        with server(compiler, ROOT) as client:
            client.open(path, path.read_text("utf-8"))
            items = client.diagnostics(path)
            check(not items, f"{path}: {items}")
            for flags in (["--no-std"], ["--no-std-module", module]):
                program: Message = {"name": "without-std", "arguments": [str(relative), *flags]}
                client.send("workspace/didChangeConfiguration", {"settings": {"programs": [program]}})
                items = client.diagnostics(path)
                check(any(d["code"] == "resolve.c-declaration" for d in items), f"{path} {flags}: {items}")
                compare(compiler, path, items, *flags, allow_other_files=True)


def multiple_files(compiler: Path, root: Path) -> None:
    app = root / "app.aoo"
    dep = root / "src" / "nested" / "lib.aoo"
    dep.parent.mkdir(parents=True)
    code = "import math:answer;\ni32 main() => answer();"
    source = "module math;\nexport i32 answer() => 42;"
    dep.write_bytes(source.encode())
    app.write_bytes(code.encode())
    first: Message = {"name": "z-main", "arguments": ["app.aoo", "src", "--no-std", "--emit", "mir=ignored.jsonl", "-O2"]}
    second: Message = {"name": "a-alone", "arguments": ["app.aoo", "--no-std"]}
    with server(compiler, root, [first, second]) as client:
        client.open(app, code)
        info = client.request("aoo/programs", uri=app.as_uri(), forRun=True)
        check(info["selected"] == "z-main" and info["programs"] == ["z-main", "a-alone"], repr(info))
        check("mir=ignored.jsonl" not in info["arguments"] and "--no-std" in info["arguments"], repr(info))
        check(not client.diagnostics(app), "failed to resolve the recursive input")
        client.open(dep, source.replace("answer", "different"))
        check(bool(client.diagnostics(app)), "unsaved library did not invalidate the caller")
        check(not client.diagnostics(dep), "library has errors")
        client.close(dep)
        check(not client.diagnostics(app), "library did not revert to disk on close")
        client.request("aoo/selectProgram", uri=app.as_uri(), name="a-alone")
        items = client.diagnostics(app)
        check(items, "switching programs failed")
        compare(compiler, app, items, "--no-std")
        client.send("workspace/didChangeConfiguration", {"settings": {"aoo": {"programs": [first]}}})
        check(not client.diagnostics(app), "configuration did not refresh the program")
        dep.write_bytes(source.replace("answer", "gone").encode())
        client.send("workspace/didChangeWatchedFiles", {"changes": [{"uri": dep.as_uri(), "type": 2}]})
        check(bool(client.diagnostics(app)), "on-disk dependency change was ignored")
        check(not (root / "ignored.jsonl").exists(), "analyzing the program created compiler output")


def c_headers(compiler: Path, root: Path) -> None:
    app = root / "native.aoo"
    header = root / "inc" / "helper.h"
    header.parent.mkdir()
    header.write_bytes(b"int answer(void);")
    (root / "api.h").write_bytes(b"#include <helper.h>\n#ifndef READY\n#error missing definition\n#endif")
    program: Message = {"name": "native", "arguments": ["native.aoo", "--no-std", "api.h", "-I", "inc", "-DREADY=1"]}
    with server(compiler, root, [program]) as client:
        client.open(app, 'import "C":answer; i32 main() => answer();')
        check(not client.diagnostics(app), "missing header search path or definition")
        prefix = "/* 中😺 */ int x = "
        client.open(header, "#warning check\n" + prefix + ";")
        items = client.diagnostics(header)
        check([d["severity"] for d in items] == [2, 1], repr(items))
        check(all(d["code"].startswith("c.") for d in items), repr(items))
        check(items[1]["range"]["start"] == {"line": 1, "character": units(prefix)}, repr(items))
        check(client.diagnostics(app), "invalid header did not affect the program")
        client.edit(header, 2, "int answer(void);")
        check(not client.diagnostics(header, 2) and not client.diagnostics(app), "header fix was ignored")
        info = client.request("aoo/programs", uri=app.as_uri(), forRun=True)
        check(set(info["files"]) == {app.as_uri(), header.as_uri()}, f"missing transitive header: {info}")


def cached_header_dependencies(compiler: Path, root: Path) -> None:
    app, entry = root / "cache-deps.aoo", root / "cache-deps.h"
    low, high = root / "cache-low", root / "cache-high"
    low.mkdir()
    dependency = low / "choice.h"
    header = b"#warning same on warm pass\nint answer(void);\nint another(void);\n"
    dependency.write_bytes(header)
    includes = b'#include <choice.h>\n#if __has_include("extra.h")\n#include "extra.h"\n#endif\n'
    entry.write_bytes(includes)
    log = root / "cache-deps.log"
    programs = [{"name": "cache-deps", "arguments": [
        app.name, entry.name, "--no-std", "-I", high.name, "-I", low.name,
    ]}]

    def code(name: str, version: int) -> str:
        return f'import "C":{name}; i32 main() => {name}(); // revision {version}'

    with server(compiler, root, programs, log=log) as client:
        def hover(name: str, version: int) -> Any:
            source = code(name, version)
            return client.request("textDocument/hover", textDocument={"uri": app.as_uri()},
                                  position={"line": 0, "character": source.rindex(name)})

        def edit(name: str, version: int) -> list[Message]:
            client.edit(app, version, code(name, version))
            return client.diagnostics(app, version)

        client.open(app, code("answer", 1))
        old = hover("answer", 1)
        check(old and "answer" in str(old), repr(old))
        check(not client.diagnostics(app), "cold pass failed")
        warnings = client.diagnostics(dependency, None)
        check(len(warnings) == 1 and warnings[0]["severity"] == 2, repr(warnings))
        check(not edit("answer", 2) and hover("answer", 2) == old, "warm pass changed the known hover")
        check(client.diagnostics(dependency, None) == warnings, "cache lost previous Clang warnings")
        check(not edit("another", 3) and "another" in str(hover("another", 3)), "translator reused the old imports")
        client.diagnostics(dependency, None)

        # No watched-file notifications. Preserve length and mtime across the edit.
        before = dependency.stat()
        dependency.write_bytes(header.replace(b"answer", b"absent"))
        os.utime(dependency, ns=(before.st_atime_ns, before.st_mtime_ns))
        after = dependency.stat()
        check((before.st_size, before.st_mtime_ns) == (after.st_size, after.st_mtime_ns), "test metadata changed")
        check(any(item["code"] == "resolve.c-declaration" for item in edit("answer", 4)), "unchanged metadata masked changed bytes")
        client.diagnostics(dependency, None)

        high.mkdir()
        (high / "choice.h").write_bytes(b"int answer(void);\n")
        check(not edit("answer", 5), "the newly created search directory did not shadow the fallback")
        client.diagnostics(dependency, None)
        (root / "extra.h").write_bytes(b"int extra(void);\n")
        check(not edit("extra", 6) and "extra" in str(hover("extra", 6)), "a previous negative __has_include answer persisted")

        # Adding an overlay must change the Clang input and should still allow
        # reusing its parsed result on later AOO-only edits.
        shadow = high / "choice.h"
        client.open(shadow, "int overlay(void);")
        check(any(item["code"] == "resolve.c-declaration" for item in edit("answer", 7)), "the unsaved overlay was ignored")
        check(not edit("overlay", 8) and "overlay" in str(hover("overlay", 8)), "the warm overlay was not translated")
        info = client.request("aoo/programs", uri=app.as_uri(), forRun=True)
        check(shadow.as_uri() in info["files"], repr(info))
        client.close(shadow)
        check(not edit("answer", 9), "closing the overlay did not restore the disk declaration")
        entry.write_bytes(b"#error broken header\n")
        for version in (10, 11):
            check(any(item["code"] == "resolve.c-declaration" for item in edit("answer", version)),
                  "a failed parse exposed the previously cached declaration")
            errors = client.diagnostics(entry, None)
            check(any("broken header" in item["message"] for item in errors), repr(errors))
        entry.write_bytes(includes)
        check(not edit("answer", 12), "repairing the header did not restore imports")

    lines = log.read_text(encoding="utf-8")
    check(lines.count("C headers cache=hit") >= 3 and lines.count("C headers cache=invalidated") >= 3
          and lines.count("C headers cache=bypass") == 2, lines)


def shared_header_cache(compiler: Path, root: Path) -> None:
    header, clock = root / "cache-shared.h", root / "cache-clock.h"
    header.write_bytes(b"int answer(void);\n#ifdef DIFFERENT\nint isolated(void);\n#endif\n")
    clock.write_bytes(b"#define CLOCK __TIME__\nstatic const char now[] = CLOCK;\nint answer(void);\n")
    shared = [root / f"cache-shared{i}.aoo" for i in range(20)]
    distinct = [root / f"cache-distinct{i}.aoo" for i in range(8)]
    timed = root / "cache-clock.aoo"
    programs = [
        {"name": path.stem, "arguments": [path.name, header.name, "--no-std"]} for path in shared
    ] + [
        {"name": path.stem, "arguments": [path.name, header.name, "--no-std", f"-DDIFFERENT={i}"]}
        for i, path in enumerate(distinct)
    ] + [{"name": timed.stem, "arguments": [timed.name, clock.name, "--no-std"]}]
    log = root / "cache-shared.log"

    def open_program(client: Client, path: Path, name: str) -> None:
        text = f'import "C":{name}; i32 main() => {name}();'
        client.open(path, text)
        check(not client.diagnostics(path), f"bad result for {path.name}")

    def events() -> list[str]:
        return re.findall(r"C headers cache=\w+.*", log.read_text(encoding="utf-8"))

    with server(compiler, root, programs, log=log) as client:
        for path in shared:
            open_program(client, path, "answer")
        cold_and_shared = events()
        check(len(cold_and_shared) == 20 and "cache=miss" in cold_and_shared[0] and
              all("cache=hit" in line for line in cold_and_shared[1:]), repr(cold_and_shared))
        for path in distinct:
            open_program(client, path, "isolated")
        check(any("entries=8" in line and "evictions=1" in line for line in events()), repr(events()))
        text = 'import "C":answer; i32 main() => answer();'
        client.edit(shared[0], 2, text + " // after eviction")
        check(not client.diagnostics(shared[0], 2) and "cache=miss" in events()[-1], repr(events()))
        open_program(client, timed, "answer")
        client.edit(timed, 2, text + " // clock")
        check(not client.diagnostics(timed, 2), "time macro bypass changed the result")
        check(all("cache=bypass" in line for line in events()[-2:]), repr(events()[-2:]))


def unreachable(compiler: Path, root: Path) -> None:
    path = root / "flow.aoo"
    code = "bool f() {\n    return true;\n    u8 testConstant = 123;\n    testConstant = 1;\n    nonExistent = 123;\n}"
    path.write_bytes(code.encode())
    program: Message = {"name": "flow", "arguments": [path.name, "--no-std"]}
    with server(compiler, root, [program]) as client:
        client.open(path, code)
        items = client.diagnostics(path)
        compare(compiler, path, items, "--no-std")
        check([d["code"] for d in items] == ["flow.unreachable", "type.unknown-name", "own.immutable"], repr(items))
        warning, unknown, immutable = items
        check(warning["severity"] == 2 and warning["tags"] == [1] and warning["range"] == {
            "start": {"line": 2, "character": 4}, "end": {"line": 4, "character": len("    nonExistent = 123;")},
        }, repr(warning))
        check(unknown["range"]["start"]["line"] == 4 and immutable["range"]["start"]["line"] == 3
              and all(d["severity"] == 1 and "tags" not in d for d in (unknown, immutable)), repr(items))
        client.edit(path, 2, "bool f() { return true; u8 x = 1; }")
        items = client.diagnostics(path, 2)
        check([d["code"] for d in items] == ["flow.unreachable"], repr(items))
        client.edit(path, 3, "bool f() { u8 x = 1; return true; }")
        check(not client.diagnostics(path, 3), "unreachable warning survived a corrected return")

        for version, (source, discarded, condition) in enumerate((
            ("/* 😀 */ i32 a() { if 1 == 3 { return 1; } else for {} }", "return 1;", "false"),
            ("i32 a() { if true { for {} } else { missing(); } }", "missing();", "true"),
            ("i32 a() { for (; false; ) { return 1; } for {} }", "return 1;", "false"),
        ), 4):
            path.write_bytes(source.encode())
            client.edit(path, version, source)
            items = client.diagnostics(path, version)
            compare(compiler, path, items, "--no-std")
            check(len(items) == 2, repr(items))
            for item, code, text in zip(items, ("flow.never-returns", "flow.unreachable"), ("i32", discarded)):
                column = units(source[:source.index(text)])
                check(item["severity"] == 2 and item["code"] == code and item["range"] == {
                    "start": {"line": 0, "character": column}, "end": {"line": 0, "character": column + units(text)},
                }, repr(item))
            check("tags" not in items[0] and items[1]["tags"] == [1]
                  and items[1]["message"] == f"Unreachable code. The condition is always {condition}.", repr(items))
        source = "i32 a(bool b) { if b { return 1; } else for {} }"
        client.edit(path, 7, source)
        check(not client.diagnostics(path, 7), "constant-condition diagnostics survived an edit")


def generic_bodies(compiler: Path, root: Path) -> None:
    path = root / "generic.aoo"
    body = "void f<type T>(T x) {\n    return;\n    u8 n = 123;\n    n = 1;\n    nonExistent = 123;\n}"
    path.write_bytes(body.encode())
    with server(compiler, root, [{"name": "generic", "arguments": [path.name, "--no-std"]}]) as client:
        client.open(path, body)
        items = client.diagnostics(path)
        compare(compiler, path, items, "--no-std")
        check([d["code"] for d in items] == ["flow.unreachable", "type.unknown-name", "own.immutable"], repr(items))
        check(items[0]["tags"] == [1] and items[0]["severity"] == 2, repr(items))
        client.edit(path, 2, body + "\nvoid g() { f(1u8); f(1u16); }")
        check(client.diagnostics(path, 2) == items, "instances duplicated or changed definition diagnostics")
        guarded = "void f<type T>(T x) { if T == u8 { missing(); } }"
        client.edit(path, 3, guarded + "\nvoid g() { f(1u16); }")
        check(not client.diagnostics(path, 3), "diagnosed a discarded branch")
        client.edit(path, 4, guarded + "\nvoid g() { f(1u8); f(1u16); }")
        errors = client.diagnostics(path, 4)
        check(len(errors) == 1 and errors[0]["code"] == "type.unknown-name"
              and "f<u8>" in errors[0]["message"] and errors[0]["relatedInformation"], repr(errors))
        client.edit(path, 5, guarded)
        check(not client.diagnostics(path, 5), "instance error survived removal of its call")
        write = "void set<type T>(T* p) { *p = 1; }"
        client.edit(path, 6, write + "\nvoid g(u8!* p) { set(p); }")
        check(not client.diagnostics(path, 6), "mutable pointee rejected")
        client.edit(path, 7, write + "\nvoid g(u8* p, u16* q) { set(p); set(q); }")
        errors = client.diagnostics(path, 7)
        check([e["code"] for e in errors] == ["own.immutable", "own.immutable"], repr(errors))
        for error, argument in zip(errors, ("u8", "u16")):
            check(f"set<{argument}>" in error["message"] and "``" not in error["message"], repr(error))
            check(error["relatedInformation"][0]["location"]["range"]["start"]["line"] == 1, repr(error))

        enum = "enum E { Red }\nvoid f<type T>(T x) { u8 n = Red; }"
        client.edit(path, 8, enum)
        items = client.diagnostics(path, 8)
        start = enum.splitlines()[1].index("Red")
        check(len(items) == 1 and items[0]["code"] == "type.unknown-name" and items[0]["range"] == {
            "start": {"line": 1, "character": start}, "end": {"line": 1, "character": start + 3},
        }, repr(items))
        calls = "\nvoid g() { f(1u8); f(true); }"
        client.edit(path, 9, enum + calls)
        check(client.diagnostics(path, 9) == items, "adding instances changed the enum diagnostic")
        client.edit(path, 10, enum.replace("u8 n", "E n") + calls)
        check(not client.diagnostics(path, 10), "the enum diagnostic survived adding the expected type")
        branch = "void f<type T>(T x, bool b) { if b {} else if true {} else { missing(); } }"
        client.edit(path, 11, branch + "\nvoid g() { f(1u8, true); f(1u16, false); }")
        items = client.diagnostics(path, 11)
        start = branch.index("missing")
        check(len(items) == 1 and items[0]["code"] == "type.unknown-name" and items[0]["range"] == {
            "start": {"line": 0, "character": start}, "end": {"line": 0, "character": start + len("missing")},
        }, repr(items))
        client.edit(path, 12, branch)
        check(client.diagnostics(path, 12) == items, "removing instances changed the runtime branch diagnostic")
        disabled = "void f<type T>(T x) if (1 == 2) { missing(); }"
        client.edit(path, 13, disabled + "\nvoid g() { f(1u8); }")
        items = client.diagnostics(path, 13)
        check(len(items) == 1 and items[0]["code"] == "type.declaration-condition"
              and items[0]["range"]["start"] == {"line": 1, "character": 11}, repr(items))
        client.edit(path, 14, disabled)
        check(not client.diagnostics(path, 14), "the declaration-condition diagnostic survived removing its call")

        args = "enum E { Red } void use(E color, u8 n) {}\nvoid f<type T>() { use(color:=Red,n:=Red); }"
        client.edit(path, 15, args + "\nvoid g() { f<u8>(); f<u16>(); }")
        items = client.diagnostics(path, 15)
        start = args.splitlines()[1].rindex("Red")
        check(len(items) == 1 and items[0]["code"] == "type.unknown-name" and items[0]["range"] == {
            "start": {"line": 1, "character": start}, "end": {"line": 1, "character": start + 3},
        }, repr(items))
        client.edit(path, 16, args.replace("n:=Red", "n:=1"))
        check(not client.diagnostics(path, 16), "argument diagnostic survived fixing the argument and removing calls")


def structured_diagnostics(compiler: Path, root: Path) -> None:
    app = root / "diagnostics.aoo"
    header = root / "release.h"
    declaration = "/* 中文😺 */ void release(void *p);"
    header.write_bytes(declaration.encode())
    function = "void free<type T>(T!* p) { release(p); }"
    caller = "void test(u8!* p) { free(p); }"
    source = f'import "C":release;\n{function}\n{caller}'
    app.write_bytes(source.encode())
    flags = ["--no-std", str(header)]
    program: Message = {"name": "diagnostics", "arguments": [app.name, *flags]}
    with server(compiler, root, [program]) as client:
        client.open(app, source)
        items = client.diagnostics(app)
        compare(compiler, app, items, *flags)
        check(len(items) == 1 and items[0]["code"] == "type.c-argument", repr(items))
        error = items[0]
        check(error["message"] == "Expected `void*?`, got `u8!*`.\nIn `free<u8>`.", repr(error))
        check(error["range"]["start"] == {"line": 1, "character": function.index("p);")}, repr(error))
        notes = {note["message"]: note["location"] for note in error["relatedInformation"]}
        check(set(notes) == {"C declaration", "Instantiated here"} and len(error["relatedInformation"]) == 2, repr(notes))
        check(notes["C declaration"]["uri"] == header.as_uri() and notes["C declaration"]["range"]["start"]
              == {"line": 0, "character": units(declaration.split("release")[0])}, repr(notes))
        check(notes["Instantiated here"]["uri"] == app.as_uri() and notes["Instantiated here"]["range"]["start"]
              == {"line": 2, "character": caller.index("free")}, repr(notes))
        client.edit(app, 2, source.replace("release(p)", "release(p as void*)"))
        check(not client.diagnostics(app, 2), "C argument diagnostic survived a valid conversion")

        nested = "type Box<type T> { public T item; }\nBox<Box<i32>> convert(Box<Box<u32>> value) => value;"
        client.edit(app, 3, nested)
        items = client.diagnostics(app, 3)
        check(len(items) == 1 and items[0]["message"] ==
              "Type mismatch.\n  Expected: `Box<Box<i32>>`\n  Got:      `Box<Box<u32>>`", repr(items))
        condition = "type B<type T> if T:type:size <= 4 {} type Bad = B<u64>;"
        client.edit(app, 4, condition)
        items = client.diagnostics(app, 4)
        check(len(items) == 1 and items[0]["code"] == "type.declaration-condition", repr(items))
        note, = items[0]["relatedInformation"]
        check(note["message"] == "Declaration condition `T:type:size <= 4`" and note["location"]["uri"] == app.as_uri()
              and note["location"]["range"]["start"]["character"] == condition.index("T:type:"), repr(note))
        client.edit(app, 5, "u8 number = 012;")
        items = client.diagnostics(app, 5)
        check(len(items) == 1 and items[0]["message"].endswith("\nhelp: Use `0o` for an octal literal."), repr(items))

    result = subprocess.run([compiler, "--emit", "types", app, *flags], capture_output=True, timeout=20)
    text = result.stderr.decode()
    check(result.returncode == 1 and f"note: C declaration at {header}:1:" in text and "1 | " + declaration in text
          and f"note: Instantiated here at {app}:3:" in text and "3 | " + caller in text, text)


def type_alias_recovery(compiler: Path, root: Path) -> None:
    path = root / "alias_edit.aoo"
    good = "type ID<type T> = T; i32 main() { ID<i32> x = 42; return x; }"
    with server(compiler, root) as client:
        client.open(path, good)
        check(not client.diagnostics(path), "initial alias did not expand")
        client.edit(path, 2, good.replace("= T;", "= ID<T*>;"))
        items = client.diagnostics(path, 2)
        check([item["code"] for item in items] == ["type.declaration-cycle"], repr(items))
        client.edit(path, 3, good)
        check(not client.diagnostics(path, 3), "alias cycle survived correction")


def header_case(compiler: Path, root: Path) -> None:
    if not root.drive:
        return
    # VS Code sends a lower-case drive even if the include directory uses an upper-case one.
    root = Path(root.anchor.lower(), *root.parts[1:]) / "case"
    app = root / "main.aoo"
    header = root / "Inc" / "h.h"
    header.parent.mkdir(parents=True)
    header.write_bytes(b"int answer(void);")
    (root / "api.h").write_bytes(b"#include <h.h>")
    upper = Path(root.anchor.upper(), *header.parent.parts[1:])
    for include in ("Inc", "inc", header.parent.as_posix(), upper.as_posix()):
        program: Message = {"name": "case", "arguments": ["main.aoo", "api.h", "-I", include]}
        with server(compiler, root, [program]) as client:
            client.open(app, 'import "C":answer; i32 main() => answer();')
            check(not client.diagnostics(app), f"-I {include}: disk header not found")
            client.open(header, header.read_text("utf-8"))
            check(not client.diagnostics(app), f"-I {include}: opening the header changed the program")
            client.edit(header, 2, "int renamed(void);")
            items = client.diagnostics(app)
            check(any(d["code"] == "resolve.c-declaration" for d in items), f"-I {include}: edit ignored: {items}")
            client.close(header)
            check(not client.diagnostics(app), f"-I {include}: closing did not restore the disk header")



def document_structure(compiler: Path, root: Path) -> None:
    path = root / "structure.aoo"
    uri = path.as_uri()
    text = ("type Array {\r\n"
            "    u8 count;\r\n"
            "public:\r\n"
            "    void new() {\r\n"
            "        /* 😺 => */ i32! x = 1;\r\n"
            "        x += 2;\r\n"
            "    }\r\n"
            "}\r\n"
            "enum Choice {\r\n"
            "    Good,\r\n"
            "else:\r\n"
            "    Bad,\r\n"
            "}")
    def folding(client: Client, uri: str) -> list[tuple[int, int]]:
        return [(item["startLine"], item["endLine"]) for item in
                client.request("textDocument/foldingRange", textDocument={"uri": uri})]
    with server(compiler, root) as client:
        client.open(path, text)
        expected = [(0, 6), (2, 6), (3, 5), (8, 11), (10, 11)]
        check(folding(client, uri) == expected, repr(folding(client, uri)))
        client.edit(path, 2, text.replace("}\r\nenum", "enum"))
        recovered = folding(client, uri)
        check(all(end < 7 for start, end in recovered if start < 7), repr(recovered))
        client.edit(path, 3, text)
        check(folding(client, uri) == expected, repr(folding(client, uri)))
        untitled = "untitled:Untitled-1"
        client.send("textDocument/didOpen", {"textDocument": {
            "uri": untitled, "languageId": "aoo", "version": 1, "text": text,
        }})
        check(folding(client, untitled) == expected, "untitled folding")
        header = root / "structure.h"
        client.open(header, "struct C { int n; };")
        for method in ("foldingRange", "documentHighlight"):
            check(client.request("textDocument/" + method, textDocument={"uri": header.as_uri()},
                                 position={"line": 0, "character": 9}) is None, method)


def symbol_highlights(compiler: Path, root: Path) -> None:
    lexical = (ROOT / "src/frontend/syntax/lexer.hpp").read_text("utf-8")
    symbols = re.findall(r'\{"([^"]+)"', lexical.split("Symbol symbols[]", 1)[1].split("};", 1)[0])
    excluded = set("(){},;:")
    path = root / "highlight.aoo"
    code = ["// Compounds and constituent spellings coexist on adjacent lines."]
    selected: dict[str, list[Message]] = {}
    for spelling in symbols:
        selected[spelling] = []
        for left, right in ((" ", " "), ("alpha", "beta"), ("左", "右")):
            # Start with a block comment to force a UTF-16 vs UTF-8 column difference.
            prefix = "/*😺*/ " + left
            pos = {"line": len(code), "character": units(prefix)}
            selected[spelling].append({"kind": 1, "range": {
                "start": pos, "end": {"line": len(code), "character": pos["character"] + len(spelling)},
            }})
            code.append(prefix + spelling + right)
    code.extend(('// ignored = => +=', 'c"ignored = => +="', 'f"ignored = => += {1+2}"'))
    text = "\r\n".join(code)
    path.write_bytes(text.encode())
    emitted = subprocess.run([compiler, "--no-std", "--emit", "token", path],
                             capture_output=True, check=False, timeout=20)
    check(emitted.stdout, repr(emitted.stderr))
    def position(offset: int, source: bytes) -> Message:
        lines = source[:offset].decode().split("\n")
        return {"line": len(lines) - 1, "character": units(lines[-1])}

    def from_lexer(output: bytes, source: bytes) -> dict[str, list[Message]]:
        result: dict[str, list[Message]] = {}
        for item in map(json.loads, output.splitlines()[1:]):
            if item["kind"] not in ("Operator", "Punctuation"):
                continue
            result.setdefault(item["spelling"], []).append({"kind": 1, "range": {
                "start": position(item["begin"], source), "end": position(item["end"], source),
            }})
        return result

    lexed = from_lexer(emitted.stdout, text.encode())
    check(set(lexed) == set(symbols), "lexer did not emit the complete fixture symbol table")
    with server(compiler, root) as client:
        def query(position: Message) -> Any:
            return client.request("textDocument/documentHighlight", textDocument={"uri": path.as_uri()}, position=position)
        client.open(path, text)
        legend = client.capabilities["semanticTokensProvider"]["legend"]["tokenTypes"]
        data = client.request("textDocument/semanticTokens/full", textDocument={"uri": path.as_uri()})["data"]
        type_positions = set()
        line = column = 0
        for delta_line, delta_column, length, kind, _ in zip(*[iter(data)] * 5):
            line += delta_line
            column = delta_column if delta_line else column + delta_column
            if length == 1 and legend[kind] == "type":
                type_positions.add((line, column))
        for spelling, sites in selected.items():
            if spelling in ("[", "]"):
                # Their grammar roles and paired ranges are asserted below.
                continue
            for site in sites:
                start = site["range"]["start"]
                for shift in range(len(spelling)):
                    result = query({**start, "character": start["character"] + shift})
                    if spelling in excluded:
                        # A caret directly after an identifier still belongs to it.
                        expected = [] if site is sites[0] else query({**start, "character": start["character"] - 1})
                        check(result == expected, f"Excluded punctuation {spelling!r}: {result!r}")
                    elif spelling[shift] in "<>" and (start["line"], start["character"] + shift) in type_positions:
                        check(result == [], f"Generic angle {spelling!r} at {start} + {shift}: {result!r}")
                    else:
                        check(result and site in result and all(item in lexed[spelling] for item in result),
                              f"{spelling!r} at {start} + {shift}: {result!r}")
                if spelling not in excluded and site is sites[0]:
                    check(query(site["range"]["end"]) == query(start), f"trailing-space caret for {spelling!r}")
        for line in range(len(code) - 3, len(code)):
            check(query({"line": line, "character": code[line].index("=")}) == [], repr(code[line]))
        client.edit(path, 2, "i32 read() => 2+3;\r\n+")
        check(len(query({"line": 1, "character": 1})) == 1, "recovered operator at edited EOF")
        client.edit(path, 3, text)
        check(selected["=>"][0] in query(selected["=>"][0]["range"]["start"]), "restored source")

        adjacent = "void f(i32! a, i32 b) { a=b; i32 x:=b; a+++b; }\n[]i32() g() => []i32()=>2;"
        client.edit(path, 4, adjacent)
        for snippet in ("f(", "a,", "b)", "b;"):
            offset = adjacent.index(snippet)
            matches = query(position(offset, adjacent.encode()))
            check(matches and query(position(offset + 1, adjacent.encode())) == matches, f"trailing caret: {snippet}")
        for snippet, spelling in (("a=b", "="), ("x:=b", ":="), ("a+++b", "++"), ("+++b", "+"), ("()=>", "=>")):
            start = adjacent.index(snippet) + snippet.index(spelling)
            if snippet == "+++b":
                start += 2
            here = position(start, adjacent.encode())
            result = query(here)
            check(result and any(entry["range"]["start"] == here
                                 and entry["range"]["end"]["character"] == here["character"] + len(spelling)
                                 for entry in result), f"{snippet}: {result}")

        compounds = (
            "import lib:**;\n"
            "type Box<type T> {}\n"
            "type Vec {\n"
            "    i32 op+(self, i32 v) => v;\n"
            "    i32* op[](self, usize i) => void;\n"
            "    i32 op<<type V>(self, V v) => 0;\n"
            "    i32 op<<<type V>(self, V v) => 0;\n"
            "}\n"
            "void test(Vec v, Box<Box<u8>> item, i32 n) {\n"
            "    Vec:op+(v, n);\n"
            "    Vec:op[](v, 0);\n"
            "    n + n; n * n; n << 1; n >> 2;\n"
            "}"
        )
        client.edit(path, 5, compounds)
        for snippet, spelling, count in (("lib:**", "**", 1), ("i32 op+", "op+", 2),
                                         ("i32* op[]", "op[]", 2), ("op<<type", "op<", 1),
                                         ("op<<<type", "op<<", 1), ("n * n", "*", 1),
                                         ("n + n", "+", 1), ("n >> 2", ">>", 1)):
            at = compounds.index(snippet) + snippet.index(spelling)
            expected_start = position(at, compounds.encode())
            for delta in range(len(spelling)):
                result = query(position(at + delta, compounds.encode()))
                check(result and len(result) == count and all(
                      item["range"]["end"]["character"] - item["range"]["start"]["character"] == len(spelling)
                      for item in result) and any(item["range"]["start"] == expected_start for item in result),
                      f"{spelling!r} in {snippet!r} at +{delta}: {result!r}")
        at = compounds.index("Box<Box<u8>>") + len("Box<Box<u8")
        for delta in range(2):
            result = query(position(at + delta, compounds.encode()))
            check(result == [], f"split generic closer: {result!r}")

        with_trivia = (
            "type Vec {\n"
            "    i32 n;\n"
            "    i32 op /* note => */ +(self, i32 v) => self.n + v;\n"
            "}\n"
            "i32 use(Vec p) => p.n;"
        )
        client.edit(path, 6, with_trivia)
        encoded = with_trivia.encode()
        at_comment = with_trivia.index("=>")
        check(query(position(at_comment, encoded)) == [], "operator name must never span a comment")
        at_operator = with_trivia.index("+(self")
        result = query(position(at_operator, encoded))
        check(result and len(result) == 2 and all(
              item["range"]["end"]["character"] <= position(at_comment, encoded)["character"]
              or item["range"]["start"]["character"] > position(at_comment, encoded)["character"]
              for item in result), f"comment intersects an operator name: {result!r}")
        for snippet in ("self.n", "p.n"):
            at = with_trivia.index(snippet) + len(snippet) - 1
            result = query(position(at, encoded))
            check(result and len(result) == 3 and all(
                  item["range"]["end"]["character"] - item["range"]["start"]["character"] == 1
                  for item in result), f"member name at shared caret boundary: {result!r}")

        for name, declaration, member in (
            ("array.aoo", "export type Array<", "    Array<T> new("),
            ("string.aoo", "export type String {", "    String fromFormat<"),
        ):
            container = ROOT / "std/container" / name
            original = container.read_bytes()
            source = original.decode()
            lines = source.splitlines()
            begin = next(i for i, line in enumerate(lines) if line.startswith(declaration))
            end = lines.index("}", begin) - 1
            public = lines.index("public:", begin, end)
            method = next(i for i in range(public, end) if lines[i].startswith(member))
            folds = ((begin, end), (public, end), (method, lines.index("    }", method, end) - 1))
            client.open(container, source)
            document = {"uri": container.as_uri()}
            ranges = client.request("textDocument/foldingRange", textDocument=document)
            check(all({"startLine": begin, "endLine": end} in ranges for begin, end in folds), repr(ranges))
            emitted = subprocess.run([compiler, "--no-std", "--emit", "token", container],
                                     capture_output=True, check=True, timeout=20)
            lexed = from_lexer(emitted.stdout, original)
            opens = [item["range"]["start"] for item in lexed["["]]
            expected: dict[str, list[Message]] = {}
            for match in re.finditer(rb"(?<!op)\[([^\]\r\n]*)\]", original):
                if position(match.start(), original) not in opens:
                    continue
                contents = match[1]
                label = ("slice type" if not contents else "array type" if contents == b"auto" else
                         "slice" if contents.startswith(b"..") or contents == b"range" else "index")
                spans = [(match.start(), match.end())] if not contents else [
                    (match.start(), match.start() + 1), (match.end() - 1, match.end())
                ]
                expected.setdefault(label, []).extend({"kind": 1, "range": {
                    "start": position(first, original), "end": position(last, original),
                }} for first, last in spans)
            expected["expression body"] = lexed["=>"]
            for item in lexed.get(":=", []):
                line, column = (cast(int, item["range"]["start"][part]) for part in ("line", "character"))
                role = "transfer assignment" if lines[line][:column].rstrip().endswith("]") else "transfer initializer"
                expected.setdefault(role, []).append(item)
            for item in lexed["="]:
                line, column = (cast(int, item["range"]["start"][part]) for part in ("line", "character"))
                prefix = lines[line][:column]
                if "{" in prefix and re.search(r"\{\w+\s*$", prefix):
                    role = "field initializer"
                elif prefix.startswith("    usize count"):
                    role = "field default"
                elif re.fullmatch(r"\s*\w+(?:\.\w+)*\s*", prefix.rsplit("{", 1)[-1]):
                    role = "assignment"
                elif prefix.startswith("export type "):
                    role = "type alias"
                else:
                    role = "declaration initializer"
                expected.setdefault(role, []).append(item)
            for label, sites in expected.items():
                for item in sites:
                    result = client.request("textDocument/documentHighlight", textDocument=document, position=item["range"]["start"])
                    matches = [] if label in ("slice", "index") else sites
                    check(result == matches, f"{name} {label} at {item}: {result!r} != {matches!r}")
            client.close(container)



def highlight_roles(compiler: Path, root: Path) -> None:
    # Each marker names the grammar group and the exact span the server must
    # return. Repeated labels assert positives, distinct labels assert negatives.
    marked = r'''
@{module|module} samples;
@{import|import} @{import module|module} other @{alias|as} tools;
@{import|import} lib:item @{alias|as} name;
@{reexport|export} lib:item;
@{export|export} @{type declaration|type} Pair@{generic open|<}@{type parameter|type} T@{generic close|>} @{positional type|[}
    T first;
    T second;
@{positional type|]}
@{type alias|type} Alias = Pair@{generic open|<}u16@{generic close|>};
@{trait declaration|trait} Clone { ... }
@{trait alias|trait} Copy = Clone;
@{trait implementation|trait} Clone @{implementation in|in} Pair@{generic open|<}@{type parameter|type} T@{generic close|>} { ... }
@{enum declaration|enum} Error @{enum tag|as} u16 @{enum for|for} Clone { Good, @{enum failure|else}: Bad }

@{type declaration|type} Buffer {
@{section public|public}:
    @{member private|private} u16@{array|[}4@{array|]} buffer;
    u16@{slice type|[]} view;
    u16@{pointer|*} pointer;
    @{dup declaration|dup} = @{dup auto|auto};
    @{destructor|~}@{receiver|self}@{mutable|!} {}
    u16@{pointer|*} @{op index|op[]}(@{receiver|self}, usize @{word|index}) => @{self value|self}.pointer;
    u16@{pointer|*} @{op index mut|op[]!}(@{receiver|self}@{mutable|!}, usize @{word|index}) => @{self value|self}.pointer;
    u16@{slice type|[]} @{op slice|op[..]}(@{receiver|self}, usize..usize range) => @{self value|self}.view;
    u16@{slice type|[]} @{op slice mut|op[..]!}(@{receiver|self}@{mutable|!}, usize..usize range) => @{self value|self}.view;
    bool @{op if|op if}(@{receiver|self}) => true;
    u16~>u16 @{op in|op in}(@{receiver|self}) => @{void value|void};
    u16~>u16 @{op in mut|op in!}(@{receiver|self}@{mutable|!}) => @{void value|void};
    @{void type|void} clear(@{receiver|self}@{mutable|!}) @{void contract|~}@{contract self|self}@{contract dot|.}pointer {
        @{void expression|~}@{self value|self}.pointer;
    }
}

@{void type|void} test@{generic open|<}@{type parameter|type} T, @{trait parameter|trait} C, @{enum parameter|enum} E@{generic close|>}(
    @{void parameter|~}Buffer b, usize idx, usize..usize rng, usize@{mutable|!} n) @{conditional declaration|if} Clone @{query in|in} T {
    @{inference|auto} x = @{dup expression|dup} b.buffer@{index|[}idx@{index|]};
    @{inference|auto} y = b.view@{slice|[}rng@{slice|]};
    @{inference|auto} z = b.view@{slice|[}..idx@{slice|]}@{index|[}idx@{index|]};
    @{type expression|type}(x) copy = x @{cast|as} u16;
    usize length = T:@{type reflection|type}:size + T:@{type reflection|type}:align;
    u16@{array|[}2@{array|]} init = @{positions|[}1, 2@{positions|]};
    @{destructure auto|auto} @{destructure|[}first, @{destructure void|void}@{destructure|]} = init;
    @{closure type|[}u16@{closure type|]}u16() closure = @{captures|[}first@{captures|]}u16() => first;
    @{closure type|[]}u16() noCapture = @{captures|[]}u16() => 2;
    @{if statement|if} Clone @{query in|in} T {
        n = n @{multiplication|*} 2;
    } @{else statement|else} {
        n = @{negation|!}n@{grant|!};
    }
    usize result = @{if expression|if} (true) n @{else expression|else} 1;
    @{loop|for} usize i @{loop in|in} 0..idx {
        @{if statement|if} i @{comparison|<} idx { @{continue|continue}; }
        @{break|break};
    }
    @{loop|for} u16 item @{loop in|in} @{iterator in|in} b {}
    @{void type|void} done = @{void value|void};
    @{return|return};
}
u16 unwrap(u16@{pointer|*}? ptr) {
    u16@{pointer|*} next = ptr @{else unwrap|else} @{return|return} 0;
    @{return|return} @{dereference|*}next;
}
usize~>usize run() { @{yield|yield} 2; @{return|return} 0; }
usize evaluate(usize n) => @{match|match} n { 0 => 2; @{else match|else} => 1; };
u16 operatorPath(Buffer b) => Buffer:@{op index|op[]}(b, 0)??;
@{void type|void} text(u16 @{word|index}) {
    // Do not highlight index, if, as or [ ] in a comment.
    /// Do not highlight index or T:type:size in documentation.
    c"index if as [ ]";
    'i';
    sink(f"index if as [ ] { @{word|index} + 1 }");
}
'''
    path = root / "highlight-roles.aoo"
    groups: dict[str, list[tuple[int, int]]] = {}
    cursor = 0
    pieces: list[str] = []
    size = 0
    for marker in re.finditer(r"@\{([^|]+)\|([^}]+)\}", marked):
        before = marked[cursor:marker.start()]
        pieces.extend((before, marker[2]))
        size += len(before)
        groups.setdefault(marker[1], []).append((size, size + len(marker[2])))
        size += len(marker[2])
        cursor = marker.end()
    pieces.append(marked[cursor:])
    text = "".join(pieces)
    lexical = (ROOT / "src/frontend/syntax/lexer.hpp").read_text("utf-8")
    keywords = set(re.findall(r'"([a-z]+)"', lexical.split("keywords[]", 1)[1].split("};", 1)[0]))
    covered = set(re.findall(r"[a-z]+", " ".join(text[a:b] for sites in groups.values() for a, b in sites)))
    check(keywords <= covered, f"Uncovered keywords: {keywords - covered}")

    def position(at: int) -> Message:
        head = text[:at]
        return {"line": head.count("\n"), "character": units(head.rsplit("\n", 1)[-1])}

    with server(compiler, root) as client:
        client.open(path, text)

        def query(at: int) -> Any:
            return client.request("textDocument/documentHighlight", textDocument={"uri": path.as_uri()}, position=position(at))

        for label, sites in groups.items():
            expected = [] if label in ("generic open", "generic close", "index", "slice") else [
                {"kind": 1, "range": {"start": position(a), "end": position(b)}} for a, b in sites
            ]
            for first, last in sites:
                for at in range(first, last):
                    check(query(at) == expected, f"{label} at {position(at)}: {query(at)!r} != {expected!r}")
        for sample in ("index, if", "index or T:", "index if as", "i';"):
            for offset in (m.start() for m in re.finditer(re.escape(sample), text)):
                check(query(offset) == [], f"non-code highlight: {sample!r} at {position(offset)}")

        text = "void f(u16[] xs, usize idx) { xs[idx;"
        client.edit(path, 2, text)
        check(query(text.rindex("[")) == [], "an unmatched bracket paired with another construct")

def watched_inputs(compiler: Path, root: Path) -> None:
    def notify(client: Client, path: Path, kind: int) -> None:
        client.send("workspace/didChangeWatchedFiles", {"changes": [
            {"uri": (root / "unrelated.aoo").as_uri(), "type": 2},
            {"uri": path.as_uri(), "type": kind},
        ]})

    app = root / "watched.aoo"
    source = root / "watched-src"
    source.mkdir()
    library = source / "new" / "module.aoo"
    program: Message = {"name": "source", "arguments": [app.name, source.name, "--no-std"]}
    with server(compiler, root, [program]) as client:
        client.open(app, "import lib:answer; i32 main() => answer();")
        check(client.diagnostics(app), "expected a missing module")
        library.parent.mkdir()
        library.write_bytes(b"module lib; export i32 answer() => 42;")
        notify(client, library, 1)
        check(not client.diagnostics(app), "new source subtree was ignored")
        library.unlink()
        notify(client, library, 3)
        check(client.diagnostics(app), "deleted module was ignored")

    entry = root / "watched.h"
    entry.write_bytes(b"#include <choice.h>")
    low = root / "include-low"
    low.mkdir()
    high = root / "include-high"
    dependency = low / "choice.h"
    shadow = high / "choice.h"
    dependency.write_bytes(b"int answer(void);")
    program = {"name": "headers", "arguments": [
        app.name, "--no-std", entry.name, "-I", high.name, "-I", low.name,
    ]}
    with server(compiler, root, [program]) as client:
        client.open(app, 'import "C":answer; i32 main() => answer();')
        check(not client.diagnostics(app), "initial header lookup failed")
        high.mkdir()
        shadow.write_bytes(b"int other(void);")
        notify(client, shadow, 1)
        check(client.diagnostics(app), "new higher priority include directory was ignored")
        shadow.unlink()
        notify(client, shadow, 3)
        check(not client.diagnostics(app), "header fallback was ignored")
        dependency.write_bytes(b"int other(void);")
        notify(client, dependency.with_name("CHOICE.H") if root.drive else dependency, 2)
        check(client.diagnostics(app), "transitive header changes were ignored")
        entry.write_bytes(b'#include "nested/missing.h"')
        notify(client, entry, 2)
        check(client.diagnostics(app), "an invalid include was ignored")
        missing = root / "nested" / "missing.h"
        missing.parent.mkdir()
        missing.write_bytes(b"int answer(void);")
        notify(client, missing, 1)
        check(not client.diagnostics(app), "newly resolved include was ignored")


def performance_logs(compiler: Path, root: Path) -> None:
    path = root / "log_sample.aoo"
    path.write_bytes(b"i32 main() => 42; // AOO_LOG_SOURCE_SENTINEL")
    settings = {"programs": [{"name": "log-sample", "arguments": [path.name]},
                             {"name": "inactive", "arguments": ["unrelated.aoo"]}], "logLevel": "info"}
    log = root / "server.stderr"
    with log.open("wb") as stderr, subprocess.Popen(
        [compiler, "lsp"], cwd=root, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr
    ) as process:
        try:
            client = Client(process)
            client.request("initialize", rootUri=root.as_uri(), initializationOptions=settings)
            client.send("initialized", {})
            client.open(path, path.read_text(encoding="utf-8"))
            hover = {"textDocument": {"uri": path.as_uri()}, "position": {"line": 0, "character": 4}}
            check(client.request("textDocument/hover", **hover), "info hover has no result")
            check(not client.diagnostics(path), "logging test input has diagnostics")

            def configure(level: str) -> None:
                client.send("workspace/didChangeConfiguration", {"settings": {"logLevel": level}})
                check(client.request("aoo/programs", uri=path.as_uri())["selected"] == "log-sample",
                      f"setting {level} changed the selected program")

            configure("verbose")
            client.send("workspace/didChangeWatchedFiles", {"changes": [
                {"uri": (root / name).as_uri(), "type": kind}
                for name in ("unrelated.aoo", "tmp/example.aoo", "tmp/sample.h", "unused.h")
                for kind in (1, 2, 3)
            ]})
            check(client.request("textDocument/hover", **hover), "hover lost after enabling verbose")
            client.send("$/cancelRequest", {"id": "cancelled-hover"})
            client.edit(path, 2, "i32 main() => 43; // AOO_LOG_SOURCE_SENTINEL")
            check(client.request("textDocument/hover", **hover), "hover lost after editing")
            check(not client.diagnostics(path, 2), "logging test edit has diagnostics")

            configure("off")
            check(client.request("textDocument/hover", **hover), "off hover has no result")
            configure("error")
            check(client.request("textDocument/hover", **hover), "error hover has no result")
            client.channel.write(b"Content-Length: 1\r\n\r\n[")
            client.channel.flush()
            rejected = client.inbox.get(timeout=client.timeout)
            check(isinstance(rejected, dict) and rejected.get("error", {}).get("code") == -32700, repr(rejected))
            check(client.request("shutdown") is None, "missing shutdown response")
            client.send("exit", {})
            check(process.wait(timeout=10) == 0, f"exit {process.returncode}")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    lines = log.read_text(encoding="utf-8")
    check(re.search(r"^\[\d{4}-\d{2}-\d{2}T[\d:]+\.\d{3}Z\] \[info\] Server started pid=\d+ executable=", lines), lines)
    check("Request received textDocument/hover id=" in lines and path.as_uri() in lines, lines)
    check(re.search(r"Request completed textDocument/hover .* total=\d+ ms queued=\d+ ms handling=\d+ ms", lines), lines)
    check(lines.count("Request received textDocument/hover") == 3, lines)
    check(lines.count("Analysis #") >= 4 and lines.count(" started trigger=") == 2, lines)
    for message in ("phase=source files", "phase=parse and lower AST", "phase=modules and names",
                    "phase=types", "phase=MIR", "phase=editor diagnostics", "phase=navigation and editor hints",
                    "Snapshot reused for textDocument/hover", "Snapshot invalidated by textDocument/didChange",
                    "Ignored workspace/didChangeWatchedFiles: no affected snapshot",
                    'Queued $/cancelRequest id="cancelled-hover"'):
        check(message in lines, f"missing {message}: {lines}")
    check("[error] Could not parse an incoming message" in lines, lines)
    check("AOO_LOG_SOURCE_SENTINEL" not in lines, lines)


def scheduled_programs(compiler: Path, root: Path) -> None:
    path, warm = root / "scheduled.aoo", root / "warm.aoo"
    programs = [{"name": file.stem, "arguments": [file.name, "--no-std"]} for file in (path, warm)]

    def at(file: Path) -> Message:
        return {"textDocument": {"uri": file.as_uri()}, "position": {"line": 0, "character": 5}}

    with server(compiler, root, programs) as client:
        client.open(path, "i32 initial() => 0;")
        client.open(warm, "i32 cached() => missing;")
        check(not client.diagnostics(path) and client.diagnostics(warm), "initial diagnostics missing")
        cached = client.request("textDocument/hover", **at(warm))
        check(cached and "cached" in str(cached), repr(cached))

        # Keep the worker occupied while the server receives the next version.
        lines = "\n".join(f"i32 fn{i}() => {i};" for i in range(2000))
        client.edit(path, 2, "i32 exactOld() => 1;\n" + lines)
        for request_id in (7, "7"):
            client.write({"jsonrpc": "2.0", "method": "textDocument/hover", "id": request_id, "params": at(path)})
        client.send("$/cancelRequest", {"id": 7})
        client.edit(path, 3, "i32 newest() => latestError;")
        client.send("textDocument/hover", at(warm), "warm")
        client.send("textDocument/hover", at(path), "newest")
        answers: dict[int | str, Message] = {}
        while len(answers) != 4:
            packet = client.inbox.get(timeout=client.timeout)
            if isinstance(packet, Exception):
                raise packet
            if "id" not in packet:
                client.pending.append(packet["params"])
                continue
            request_id = packet["id"]
            check(request_id not in answers, f"duplicate response: {packet}")
            answers[request_id] = packet
        check(answers[7]["error"]["code"] == -32800, repr(answers[7]))
        check("exactOld" in str(answers["7"]["result"]), "an uncancelled request lost its original revision")
        check(answers["warm"]["result"] == cached, "another program lost its cached result")
        check(list(answers).index("warm") < list(answers).index("7"), "the cached query waited for the busy worker")
        check("newest" in str(answers["newest"]["result"]), repr(answers["newest"]))
        issues = client.diagnostics(path, 3)
        check(any("latestError" in item["message"] for item in issues), repr(issues))
        check(not any(packet["uri"] == warm.as_uri() for packet in client.pending), "unchanged program was republished")

        client.send("$/cancelRequest", {"id": "7"})  # Already completed.
        client.close(path)
        check(not client.diagnostics(path, None), "closing failed to clear diagnostics")
        client.open(path, "i32 reopened() => 42;")
        result = client.request("textDocument/hover", **at(path))
        check("reopened" in str(result) and not client.diagnostics(path), repr(result))


def shared_program_inputs(compiler: Path, root: Path) -> None:
    left, right, dep = (root / f"scheduling_{name}.aoo" for name in ("left", "right", "shared"))
    code = "import shared:answer; i32 main() => answer();"
    source = "module shared; export i32 answer() => 1;"
    dep.write_bytes(source.encode())
    programs = [{"name": file.stem, "arguments": [file.name, dep.name, "--no-std"]} for file in (left, right)]
    with server(compiler, root, programs) as client:
        client.open(left, code)
        client.open(right, code)
        check(not client.diagnostics(left) and not client.diagnostics(right), "shared dependency is missing")
        client.open(dep, source.replace("answer", "other"))
        for file in (left, right):
            issues = client.diagnostics(file)
            check(any(item["code"] == "resolve.missing-export" for item in issues), repr(issues))
        check(not client.diagnostics(dep), "the dependency's own diagnostics were incorrect")
        client.close(dep)
        check(not client.diagnostics(left) and not client.diagnostics(right), "both programs must revert to the disk input")


def moved_program_inputs(compiler: Path, root: Path) -> None:
    old, moved = root / "old-inputs", root / "moved-inputs"
    old.mkdir()
    dep, app = old / "lib.aoo", root / "directory_move.aoo"
    dep.write_bytes(b"module lib; export i32 answer() => 5;")
    programs = [
        {"name": "old", "arguments": [str(dep), "--no-std"]},
        {"name": "app", "arguments": [str(app), str(moved / dep.name), "--no-std"]},
    ]
    with server(compiler, root, programs) as client:
        client.open(dep, "module lib; export i32 other() => 5;")
        client.open(app, "import lib:answer; i32 main() => answer();")
        check(not client.diagnostics(dep) and client.diagnostics(app), "unexpected initial inputs")
        check(old.resolve().parent == root and moved.resolve().parent == root, "unexpected move paths")
        old.rename(moved)
        client.send("workspace/didChangeWatchedFiles", {"changes": [
            {"uri": old.as_uri(), "type": 3}, {"uri": moved.as_uri(), "type": 1},
        ]})
        check(not client.diagnostics(app), "the moved file used the unsaved overlay for its old URI")


def structural_inputs(compiler: Path, root: Path) -> None:
    app = root / "structural.aoo"
    source_root = root / "input.aoo"
    source_root.mkdir()
    incoming = source_root / "incoming.v2"
    parked = root / "parked-structural"
    parked.mkdir()
    (parked / "lib.aoo").write_bytes(b"module lib; export i32 answer() => 42;")
    code = "import lib:answer; i32 main() => answer();"
    log = root / "structural.log"
    programs = [{"name": "structural", "arguments": [app.name, source_root.name, "--no-std"]}]

    def event(client: Client, path: Path, kind: int) -> None:
        client.send("workspace/didChangeWatchedFiles", {"changes": [{"uri": path.as_uri(), "type": kind}]})

    with server(compiler, root, programs, log=log) as client:
        client.open(app, code)
        check(client.diagnostics(app), "expected a missing module")
        parked.rename(incoming)
        event(client, incoming, 1)
        check(not client.diagnostics(app), "new dotted directory was not scanned")
        known = incoming / "lib.aoo"
        before = log.read_text(encoding="utf-8").count("Program inputs collected")
        known.write_bytes(b"module lib; export i32 different() => 42;")
        event(client, known, 2)
        check(client.diagnostics(app), "content change did not invalidate the cached program")
        after = log.read_text(encoding="utf-8").count("Program inputs collected")
        check(before == after, "same-identity content change rescanned the directory")
        gone = root / "structural-away"
        source_root.rename(gone)
        event(client, source_root, 3)
        check(any(item["code"] == "input.file" for item in client.diagnostics(app)),
              "moving an explicit directory ending in .aoo was ignored")
        (gone / incoming.name / known.name).write_bytes(b"module lib; export i32 answer() => 42;")
        gone.rename(source_root)
        event(client, source_root, 1)
        check(not client.diagnostics(app), "restoring the explicit directory did not restore the program")

        added = source_root / "fresh.aoo"
        added.write_bytes(b"module fresh; export i32 fresh() => 1;")
        client.open(added, added.read_text(encoding="utf-8"))
        info = client.request("aoo/programs", uri=added.as_uri())
        check(info["selected"] == "structural", "opening a new directory member requires no watcher event")
        check(not client.diagnostics(added), "new member did not inherit the configured program")
        check(not client.diagnostics(app), "recollection lost the original program")
        info = client.request("aoo/programs", uri=app.as_uri(), forRun=True)
        check(set(info["files"]) == {app.as_uri(), added.as_uri()}, repr(info))


def structural_header_events(compiler: Path, root: Path) -> None:
    app, entry = root / "moved-include.aoo", root / "moved-include.h"
    include = root / "include.h"
    include.mkdir()
    (include / "choice.h").write_bytes(b"int answer(void);")
    entry.write_bytes(b"#include <choice.h>\n")
    programs = [{"name": "headers", "arguments": [app.name, entry.name, "--no-std", "-I", include.name]}]

    def event(client: Client, kind: int) -> None:
        client.send("workspace/didChangeWatchedFiles", {"changes": [{"uri": include.as_uri(), "type": kind}]})

    with server(compiler, root, programs) as client:
        code = 'import "C":answer; i32 main() => answer();'
        client.open(app, code)
        check(not client.diagnostics(app), "failed to resolve the test header")
        parked = root / "include-away"
        include.rename(parked)
        event(client, 3)
        check(any(item["code"] == "resolve.c-declaration" for item in client.diagnostics(app)),
              "moving an include directory ending in .h returned the old Clang declaration")
        parked.rename(include)
        event(client, 1)
        check(not client.diagnostics(app), "restoring the include directory did not invalidate the failed search")


def unreported_source_move(compiler: Path, root: Path) -> None:
    old, moved = root / "old-alias", root / "new-alias"
    old.mkdir()
    source, app = old / "lib.aoo", root / "disk-identity.aoo"
    source.write_bytes(b"module lib; export i32 disk() => 1;")
    settings = [{"name": "disk-identity", "arguments": [app.name, str(moved / source.name), "--no-std"]}]
    overlay = "module lib; export i32 overlay() => 2;"
    code = "import lib:disk; i32 main() => disk();"
    with server(compiler, root, settings) as client:
        client.open(source, overlay)
        client.open(app, code)
        check(client.diagnostics(app), "the moved input should start out missing")
        old.rename(moved)
        # The same inode now belongs to the other program's explicit path.
        # A new analysis must match it using today's identity of the open buffer.
        client.edit(app, 2, code + " // after the filesystem move")
        check(not client.diagnostics(app, 2), "the moved source inherited the old path's overlay")
        run = client.request("aoo/programs", uri=app.as_uri(), forRun=True)
        check(run["files"] == [app.as_uri()], repr(run))


def concurrent_collection(compiler: Path, root: Path) -> None:
    slow, hot = root / "collection.aoo", root / "collection-hot.aoo"
    source_root = root / "collection-src"
    source_root.mkdir()
    incoming = source_root / "nested"
    parked = root / "collection-parked"
    parked.mkdir()
    # A sizable membership refresh leaves time for the protocol thread to
    # receive subsequent requests before the analysis worker returns.
    for i in range(160):
        (parked / f"module{i:03}.aoo").write_text(f"module input{i};", encoding="utf-8")
    programs = [
        {"name": "slow", "arguments": [slow.name, source_root.name, "--no-std"]},
        {"name": "hot", "arguments": [hot.name, "--no-std"]},
    ]

    def at(path: Path) -> Message:
        return {"textDocument": {"uri": path.as_uri()}, "position": {"line": 0, "character": 5}}

    with server(compiler, root, programs) as client:
        client.open(slow, "i32 exactOld() => 1;")
        client.open(hot, "i32 cached() => 2;")
        check(not client.diagnostics(slow) and not client.diagnostics(hot), "initial diagnostics missing")
        cached = client.request("textDocument/hover", **at(hot))
        parked.rename(incoming)
        client.send("workspace/didChangeWatchedFiles", {"changes": [{"uri": incoming.as_uri(), "type": 1}]})
        client.send("textDocument/hover", at(slow), "old")
        client.edit(slow, 2, "i32 newest() => 3;")
        client.send("textDocument/hover", at(hot), "hot")
        client.send("textDocument/hover", at(slow), "newest")
        replies: dict[str, Any] = {}
        while len(replies) < 3:
            message = client.receive()
            if "id" in message:
                replies[message["id"]] = message["result"]
            else:
                client.pending.append(message["params"])
        check(list(replies)[0] == "hot" and replies["hot"] == cached, "unrelated cache waited for input collection")
        check("exactOld" in str(replies["old"]) and "newest" in str(replies["newest"]), repr(replies))
        check(not client.diagnostics(slow, 2), "newest content was not published")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    compiler = parser.parse_args(namespace=RunnerOptions()).executable.resolve()
    with TemporaryDirectory(dir=compiler.parent) as directory:
        root = Path(directory)
        subcommand(compiler, root)
        performance_logs(compiler, root)
        scheduled_programs(compiler, root)
        shared_program_inputs(compiler, root)
        moved_program_inputs(compiler, root)
        structural_inputs(compiler, root)
        structural_header_events(compiler, root)
        unreported_source_move(compiler, root)
        concurrent_collection(compiler, root)
        watched_inputs(compiler, root)
        cached_header_dependencies(compiler, root)
        shared_header_cache(compiler, root)
        named_argument_fixes(compiler, root)
        label_separator_fixes(compiler, root)
        single_file(compiler, root)
        type_depth(compiler, root)
        instantiation_limits(compiler, root)
        nesting_recovery(compiler, root)
        standard_library(compiler)
        multiple_files(compiler, root)
        c_headers(compiler, root)
        structured_diagnostics(compiler, root)
        unreachable(compiler, root)
        generic_bodies(compiler, root)
        type_alias_recovery(compiler, root)
        header_case(compiler, root)
        document_structure(compiler, root)
        symbol_highlights(compiler, root)
        highlight_roles(compiler, root)
    print("passed stdio lifecycle, CLI parity, standard library, UTF-16, edits, program selection, "
          "disk changes and Clang headers")


if __name__ == "__main__":
    main()