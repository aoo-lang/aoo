from __future__ import annotations

from collections.abc import Generator
from contextlib import contextmanager, nullcontext
import json
import subprocess
from pathlib import Path
from queue import Queue
from threading import Thread
from typing import Any, BinaryIO

import check_process
from check_runner import DISABLE_UNUSED, UNUSED_CODES
from test_frontend import check, diagnostic_messages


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
    def __init__(self, process: subprocess.Popen[bytes], *, unused: bool = False, discarded: bool = False):
        assert process.stdin and process.stdout
        self.channel = process.stdin
        self.inbox: Queue[Message | Exception] = Queue()
        self.timeout = 20
        self.next_id = 0
        self.pending: list[Message] = []
        self.capabilities: Message = {}
        self.unused = unused
        self.discarded = discarded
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
        message = check_process.receive(self.inbox, self.timeout)
        if isinstance(message, Exception):
            raise message
        check(message.get("jsonrpc") == "2.0" and "error" not in message, repr(message))
        check(message.get("method") in (None, "textDocument/publishDiagnostics", "workspace/inlayHint/refresh"), repr(message))
        # Standalone documents have no program arguments. Keep the fixture
        # diagnostics comparable with configured programs in legacy checks.
        if message.get("method") == "textDocument/publishDiagnostics":
            params = message["params"]
            params["diagnostics"] = [issue for issue in params["diagnostics"]
                                     if (self.unused or issue["code"] not in UNUSED_CODES)
                                     and (self.discarded or issue["code"] != "flow.discarded")]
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
           log: Path | None = None, unused: bool = False, discarded: bool = False,
           folders: list[Path] | None = None) -> Generator[Client, None, None]:
    command = [compiler, "lsp", "--stdio"] if stdio else [compiler, "lsp"]
    with (log.open("wb") if log else nullcontext(subprocess.PIPE)) as stderr, check_process.popen(
        command, cwd=root, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr
    ) as process:
        try:
            client = Client(process, unused=unused, discarded=discarded)
            configured = programs or []
            if not unused:
                configured = [{**program, "arguments": [*DISABLE_UNUSED, *program.get("arguments", [])]}
                              if isinstance(program.get("arguments"), list) else program for program in configured]
            workspace = {} if folders is None else {"workspaceFolders": [{"uri": item.as_uri(), "name": item.name} for item in folders]}
            response = client.request("initialize", rootUri=root.as_uri(), capabilities=capabilities or {}, **workspace,
                                      initializationOptions={"programs": configured, "logLevel": "verbose" if log else "off"})
            client.capabilities = response["capabilities"]
            check(client.capabilities["positionEncoding"] == "utf-16", repr(response))
            client.send("initialized", {})
            yield client
            check(client.request("shutdown") is None, "missing shutdown response")
            client.send("exit", {})
            # A shutdown response can precede the final analysis worker cleanup.
            check(check_process.wait_for_exit(process, 120) == 0, f"exit {process.returncode}")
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
    result = check_process.run([compiler, *DISABLE_UNUSED, "--emit", "mir", path, *args], capture_output=True, timeout=20, check=False)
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
              for d in actual if d["code"] != "flow.discarded"]
    check(expected == values, f"{path}: {expected!r} != {values!r}")