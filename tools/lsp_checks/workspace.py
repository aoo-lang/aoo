from __future__ import annotations

import re
import subprocess
from pathlib import Path
from typing import Any

import check_process
from test_frontend import check

from .client import Message, Client, server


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
    with log.open("wb") as stderr, check_process.popen(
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
            rejected = check_process.receive(client.inbox, client.timeout)
            check(isinstance(rejected, dict) and rejected.get("error", {}).get("code") == -32700, repr(rejected))
            check(client.request("shutdown") is None, "missing shutdown response")
            client.send("exit", {})
            check(check_process.wait_for_exit(process, 10) == 0, f"exit {process.returncode}")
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
                    "phase=types", "phase=MIR", "phase=editor diagnostics", "phase=name navigation",
                    "phase=typed navigation", "phase=editor hints",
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
            packet = check_process.receive(client.inbox, client.timeout)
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