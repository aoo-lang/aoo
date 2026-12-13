"""Exercise the real stdio language server and compare its diagnostics with the CLI."""

from __future__ import annotations

import argparse
from collections.abc import Generator
from contextlib import contextmanager
import json
from pathlib import Path
from queue import Queue
import subprocess
from tempfile import TemporaryDirectory
from threading import Thread
from typing import Any, BinaryIO

from test_frontend import DIAGNOSTIC, ROOT, RunnerOptions, check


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
        self.next_id = 0
        self.pending: list[Message] = []
        self.capabilities: Message = {}
        Thread(target=frames, args=(process.stdout, self.inbox), daemon=True).start()

    def send(self, method: str, params: Message, request_id: str | None = None) -> None:
        payload: Message = {"jsonrpc": "2.0", "method": method, "params": params}
        if request_id:
            payload["id"] = request_id
        data = json.dumps(payload, ensure_ascii=False).encode()
        header = f"Content-Length: {len(data)}\r\nContent-Type: application/vscode-jsonrpc; charset=utf-8\r\n\r\n"
        self.channel.write(header.encode() + data)
        self.channel.flush()

    def receive(self) -> Message:
        message = self.inbox.get(timeout=20)
        if isinstance(message, Exception):
            raise message
        check(message.get("jsonrpc") == "2.0" and "error" not in message, repr(message))
        check(message.get("method") in (None, "textDocument/publishDiagnostics"), repr(message))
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
           capabilities: Message | None = None) -> Generator[Client, None, None]:
    with subprocess.Popen([compiler, "lsp"], cwd=root, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
        try:
            client = Client(process)
            response = client.request("initialize", rootUri=root.as_uri(), capabilities=capabilities or {},
                                      initializationOptions={"programs": programs or []})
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
            assert process.stderr
            check(not (error := process.stderr.read()), f"unexpected stderr: {error!r}")


def units(text: str) -> int:
    return len(text.encode("utf-16-le")) // 2


def compare(compiler: Path, path: Path, actual: list[Message], *args: str) -> None:
    result = subprocess.run([compiler, "--emit", "mir", path, *args], capture_output=True, timeout=20, check=False)
    lines = path.read_text("utf-8-sig").split("\n")
    expected: list[tuple[object, ...]] = []
    for line in result.stderr.decode().splitlines():
        match = DIAGNOSTIC.fullmatch(line)
        assert match and Path(match[1]) == path, line
        row, column = int(match[2]) - 1, int(match[3]) - 1
        expected.append((match[7], match[8], 1 if match[6] == "error" else 2, row, units(lines[row][:column])))
    check(result.returncode == int(any(entry[2] == 1 for entry in expected)), str(result.returncode))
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
    invalid = subprocess.run([compiler, "lsp", "--emit", "types"], cwd=root, capture_output=True, timeout=10, check=False)
    check(invalid.returncode == 1 and not invalid.stdout and b"aoo lsp" in invalid.stderr, repr(invalid))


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
        previous = next(d for d in items if d["code"] == "resolve.shadowing")["relatedInformation"][0]["location"]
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
            path = ROOT / "examples" / f"{example}.aoo"
            client.open(path, path.read_bytes().decode())
            compare(compiler, path, client.diagnostics(path))
            client.close(path)
            check(not client.diagnostics(path, None), "diagnostics survived close")


def standard_library(compiler: Path) -> None:
    for name, module in (("io.aoo", "std:io"), ("mem.aoo", "std:mem"), ("std.aoo", "std")):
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
                compare(compiler, path, items, *flags)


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


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    compiler = parser.parse_args(namespace=RunnerOptions()).executable.resolve()
    with TemporaryDirectory(dir=compiler.parent) as directory:
        root = Path(directory)
        subcommand(compiler, root)
        single_file(compiler, root)
        standard_library(compiler)
        multiple_files(compiler, root)
        c_headers(compiler, root)
        header_case(compiler, root)
    print("passed stdio lifecycle, CLI parity, standard library, UTF-16, edits, program selection, "
          "disk changes and Clang headers")


if __name__ == "__main__":
    main()