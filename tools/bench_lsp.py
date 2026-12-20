"""Opt-in AOO LSP benchmark. Run python -B tools/bench_lsp.py AOO --json run.json.

The short default is warm navigation, quick fix, editing recovery, a synthetic
80 ms cancellation stream and a small no-std edit. Select families with repeated
--scenario flags. 'all' excludes 'stress' (long checked-arithmetic bodies)
and 'stages' (concurrent editor requests with a cold-process cross-check).
For 'stages', metrics start at the last edit or watcher event. The stable
barrier includes final diagnostics for all affected programs. at_stable
excludes subsequent verification requests, which are included in retained.
Each repetition uses a fresh server and waits for a checked snapshot before
timing. Startup and real editor performance are outside the measurements.
Use verbose logging for input counts, invalidations and analysis breakdowns.
The edits family is synthetic, not an editor trace. Latencies are wall times
from the client's monotonic clock (before writing through receipt of the full
response body). Server queue/handling and phase counters overlap these times.
JSON null denotes an unavailable measurement. Process counters use Windows
APIs, with current private bytes separate from lifetime peak working set.
"""

from __future__ import annotations

import argparse
from collections import Counter
from contextlib import contextmanager
from dataclasses import dataclass
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import re
import shutil
from statistics import median
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Condition, Event, Lock, Thread, Timer
from time import monotonic_ns, sleep

import check_process
from lsp_checks.client import Client, units


ROOT = Path(__file__).resolve().parents[1]
SCRATCH = ROOT / "out/agent-windows-x64-debug/scratch/LSP-20261217-benchmark"
STD = ROOT / "std"
SOURCE = """u64 wide(u32 x) => x;
i32 answer() => 42;
i32 main() {
    return answer();
}"""
FIX = "void f(i32 x) {}\ni32 main() {\n    f(x = 1);\n    return 0;\n}"
TOKENS = "semanticTokens/full"
HINTS = "inlayHint"
HIGHLIGHTS = "documentHighlight"
HOVER = "hover"
DEFINITION = "definition"
FOLD = "foldingRange"
ACTION = "codeAction"
WARM = (HOVER, DEFINITION, HIGHLIGHTS, FOLD, TOKENS, HINTS)
LEVELS = ("off", "error", "info", "verbose")
FAMILIES = ("warm", "large", "edits", "recovery", "documents", "workspace", "sources",
            "lines", "generic", "headers", "nested", "library", "soak")


def require(ok, description):
    if not ok:
        raise ValueError(description)


def now():
    return monotonic_ns() / 1_000_000


def snapshot(process):
    """Windows process counters. Peak working set covers the entire process."""
    if os.name != "nt":
        return None
    import ctypes as c
    handle = c.c_void_p(int(process._handle))
    times = (c.c_uint64 * 4)()
    # PROCESS_MEMORY_COUNTERS_EX has two DWORDs followed by nine SIZE_Ts.
    class Memory(c.Structure):
        _fields_ = [("size", c.c_uint32), ("faults", c.c_uint32), ("values", c.c_size_t * 9)]

    mem = Memory()
    mem.size = c.sizeof(mem)
    cpu = c.windll.kernel32.GetProcessTimes(handle, *(c.byref(times, 8 * i) for i in range(4)))
    memory = c.windll.psapi.GetProcessMemoryInfo(handle, c.byref(mem), mem.size)
    return {"cpu_ms": (times[2] + times[3]) / 10000 if cpu else None,
            "private_bytes": mem.values[8] if memory else None,
            "working_set_bytes": mem.values[1] if memory else None,
            "peak_working_set_bytes": mem.values[0] if memory else None}


def log_metrics(lines, level, marker, requests):
    """Use the completed warm-up request as the boundary on the stderr stream."""
    if level not in ("info", "verbose"):
        return None
    analyses = {}
    invalidations, reuse, triggers = Counter(), Counter(), Counter()
    pending = []
    active = False
    for line in lines:
        if match := re.search(r'Request completed (\S+) id="?(\w+)"?.* queued=(\d+) ms handling=(\d+) ms', line):
            method, key, queued, handling = match.groups()
            if key == marker:
                active = True
            if key in requests:
                requests[key].update(queued_ms=int(queued), handling_ms=int(handling))
        if not active or "shutdown" in line:
            continue
        if answer := re.search(r'Delivered id="?(\w+)"? stage=(\w+)', line):
            if answer[1] in requests:
                requests[answer[1]]["stage"] = answer[2]
        if match := re.search(r"Analysis #(\d+) (.+)", line):
            key, body = match.groups()
            item = analyses.setdefault(key, {"id": int(key), "elapsed_ms": None, "files": None,
                                             "phase_ms": None, "state": "started"})
            if stage := re.match(r"phase=(.+) duration=(\d+) ms", body):
                name, value = stage.groups()
                phases = item["phase_ms"] = item["phase_ms"] or {}
                phases[name] = phases.get(name, 0) + int(value)
            elif published := re.match(r"published stage=(\w+) elapsed=(\d+) ms items=(\d+) answered=(\d+)", body):
                item.setdefault("publications", []).append(dict(stage=published[1], elapsed_ms=int(published[2]),
                                                               items=int(published[3]), answered=int(published[4])))
            elif start := re.match(r"started trigger=(\S+) reason=(.*?) revision=(\d+)", body):
                trigger, reason, revision = start.groups()
                triggers[trigger] += 1
                item.update(trigger=trigger, reason=reason, revision=int(revision))
            elif end := re.match(r"finished programs=\d+ files=(\d+) duration=(\d+) ms", body):
                item.update(files=int(end[1]), elapsed_ms=int(end[2]), state="finished")
            elif body.startswith("abandoned"):
                item.update(state="abandoned")
        if m := re.search(r"Snapshot invalidated by (.*?) file=", line):
            invalidations[m[1]] += 1
        if m := re.search(r"Snapshot reused for (\S+)", line):
            reuse[m[1]] += 1
        if m := re.search(r"Queued .* pending=(\d+)", line):
            pending.append(int(m[1]))
    require(active, "missing warm-up boundary in server log")
    return {"analyses": list(analyses.values()), "triggers": triggers,
            "invalidations": invalidations if level == "verbose" else None,
            "reuse": reuse if level == "verbose" else None,
            "server_max_pending": max(pending, default=None)}


class Session(Client):
    """Reuse Client's writer and notifications, receive without serializing requests."""

    def __init__(self, process, row, timeout):
        self.process = process
        self.row = row
        self.timeout = timeout
        self.channel = process.stdin
        self.writer = Lock()
        self.changed = Condition()
        self.error = None
        self.responses = {}
        self.sent = row["requests"]
        self.inflight = set()
        self.documents = {}
        self.versions = {}
        self.diagnostics_received = []
        self.lines = []
        self.marker = None
        self.origin = now()
        self.threads = [Thread(target=self.read, daemon=True), Thread(target=self.stderr, daemon=True)]
        for thread in self.threads:
            thread.start()

    def write(self, payload):
        with self.writer:
            super().write(payload)

    def stderr(self):
        for line in self.process.stderr:
            self.lines.append(line.decode("utf-8", "replace"))

    def read(self):
        try:
            pipe = self.process.stdout
            while header := pipe.readline():
                require(header.startswith(b"Content-Length: ") and pipe.readline() == b"\r\n", "invalid stdout frame")
                size = int(header.split(b":")[1])
                raw = pipe.read(size)
                received = now() - self.origin
                require(len(raw) == size, "short stdout frame")
                packet = json.loads(raw)
                method = packet.get("method")
                if method and method.endswith("/refresh"):
                    self.reply(packet)
                    self.row["refreshes"] += 1
                    self.row.setdefault("refresh_events", []).append({"method": method, "ms": received})
                    continue
                with self.changed:
                    if method == "textDocument/publishDiagnostics":
                        params = packet["params"]
                        uri, version = params["uri"], params.get("version")
                        self.diagnostics_received.append((uri, version, received, params["diagnostics"]))
                        self.row["diagnostics"].append({
                            "document": self.documents.get(uri), "version": version, "received_ms": received,
                            "superseded": self.versions.get(uri) != version,
                            "codes": [issue.get("code") for issue in params["diagnostics"]]})
                    else:
                        key = packet.get("id")
                        require(not method and key in self.inflight, "unknown or duplicate response")
                        self.inflight.remove(key)
                        self.sent[key].update(received_ms=received, elapsed_ms=received - self.sent[key]["sent_ms"],
                                              bytes=size, error=packet.get("error", {}).get("code"))
                        self.responses[key] = packet
                    self.changed.notify_all()
            raise EOFError("server closed stdout")
        except Exception as error:
            with self.changed:
                self.error = error
                self.changed.notify_all()

    def wait(self, ready):
        deadline = now() + self.timeout * 1000
        with self.changed:
            while not ready():
                if self.error:
                    raise self.error
                remaining = (deadline - now()) / 1000
                if remaining <= 0:
                    raise TimeoutError("no matching reply or diagnostics")
                self.changed.wait(min(remaining, 0.1))

    def ask(self, method, params):
        with self.changed:
            key = f"b{len(self.sent)}"
            self.inflight.add(key)
            uri = params.get("textDocument", {}).get("uri")
            self.sent[key] = {"id": key, "method": method, "version": self.versions.get(uri),
                              "sent_ms": now() - self.origin, "queued_ms": None, "handling_ms": None}
            if self.marker and method != "shutdown":
                self.row["max_pending"] = max(self.row["max_pending"], len(self.inflight))
        self.send(method, params, key)
        return key

    def get(self, key, cancelled=False):
        self.wait(lambda: key in self.responses)
        packet = self.responses.pop(key)
        if "error" in packet:
            require(cancelled and packet["error"]["code"] == -32800, f"request {key} failed")
            return None
        return packet["result"]

    def change(self, path, version, text):
        uri = path.as_uri()
        with self.changed:
            self.documents.setdefault(uri, len(self.documents))
            self.versions[uri] = version
            stamp = now() - self.origin
        if version == 1:
            self.open(path, text)
        else:
            self.edit(path, version, text)
            self.row["edits"].append({"version": version, "sent_ms": stamp, "bytes": len(text.encode())})
        return stamp

    def published(self, path, version, since, expected=None):
        uri = path.as_uri()
        def matching():
            return next((entry for entry in self.diagnostics_received
                         if entry[:2] == (uri, version) and entry[2] >= since), None)
        self.wait(matching)
        _, _, stamp, issues = matching()
        codes = [issue.get("code") for issue in issues]
        valid = expected in codes if expected else not issues
        require(valid, f"diagnostics v{version} expected {expected}, got {codes[:4]}")
        return stamp, issues

    def measure(self, key, name):
        self.row["metrics_ms"][name] = self.sent[key]["elapsed_ms"]

    def begin(self, marker):
        self.marker = marker
        self.row["warmup_through"] = marker
        self.row["baseline"] = snapshot(self.process)
        self.row["start_ms"] = now() - self.origin

    def finish(self):
        self.row["end_ms"] = now() - self.origin
        self.row["retained"] = snapshot(self.process)
        before, after = self.row["baseline"], self.row["retained"]
        if before and before["cpu_ms"] is not None and after["cpu_ms"] is not None:
            self.row["cpu_ms"] = after["cpu_ms"] - before["cpu_ms"]
        require(self.get(self.ask("shutdown", {})) is None, "shutdown result")
        self.send("exit", {})
        require(check_process.wait_for_exit(self.process, self.timeout) == 0, "nonzero server exit")
        for t in self.threads:
            t.join(self.timeout)
            require(not t.is_alive(), "reader did not exit")
        require(isinstance(self.error, EOFError) and not self.inflight, "incomplete protocol shutdown")
        self.row["shutdown"] = True
        self.row["server"] = log_metrics(self.lines, self.row["log_level"], self.marker, self.sent)


@contextmanager
def session(exe, directory, programs, row, timeout):
    with check_process.popen([exe, "lsp", "--stdio"], cwd=directory, stdin=subprocess.PIPE,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE) as proc:
        expired = Event()
        def abort():
            expired.set()
            if proc.poll() is None:
                proc.kill()
        # Also bound a pipe write to a wedged server.
        watchdog = Timer(timeout * 3 + 15, abort)
        watchdog.start()
        client = Session(proc, row, timeout)
        try:
            caps = {"textDocument": {"definition": {"linkSupport": True}, "hover": {"contentFormat": ["markdown"]}},
                    "workspace": {"inlayHint": {"refreshSupport": True}, "semanticTokens": {"refreshSupport": True}}}
            result = client.get(client.ask("initialize", {
                "rootUri": directory.as_uri(), "capabilities": caps,
                "initializationOptions": {"programs": programs, "logLevel": row["log_level"]}}))
            client.legend = result["capabilities"]["semanticTokensProvider"]["legend"]["tokenTypes"]
            client.send("initialized", {})
            yield client
            client.finish()
        finally:
            watchdog.cancel()
            watchdog.join()
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            if expired.is_set():
                raise TimeoutError("session deadline")


def pos(line, character):
    return {"line": line, "character": character}


def span(line, start, length):
    return {"start": pos(line, start), "end": pos(line, start + length)}


def parameters(path, source, target="answer", occurrence="return "):
    lines = source.split("\n")
    for i, line in enumerate(lines):
        if occurrence + target in line:
            column = units(line[:line.index(occurrence + target) + len(occurrence)])
            return {"textDocument": {"uri": path.as_uri()}, "position": pos(i, column + 1),
                    "range": {"start": pos(0, 0), "end": pos(len(lines) - 1, units(lines[-1]))}}
    raise ValueError("missing benchmark target")


def tokens(data, legend):
    require(data and len(data) % 5 == 0, "bad semantic token array")
    line = column = 0
    for i in range(0, len(data), 5):
        delta, offset, width, kind, _ = data[i:i + 5]
        line += delta
        column = offset if delta else column + offset
        yield line, column, width, legend[kind]


def validate(client, method, value, path, symbol="answer", shift=0, large=False):
    require(value, f"empty {method}")
    call = span(3 + shift, 11, len(symbol))
    declaration = span(1 + shift, 4, len(symbol))
    if method == HOVER:
        require(symbol in str(value["contents"]) and value["range"] == call, "wrong hover target")
    elif method == DEFINITION:
        require(len(value) == 1 and value[0]["targetUri"] == path.as_uri()
                and value[0]["targetSelectionRange"] == declaration, "wrong definition")
    elif method == HIGHLIGHTS:
        require([x["range"] for x in value] == [declaration, call], "wrong highlights")
    elif method == TOKENS:
        decoded = tokens(value["data"], client.legend)
        require((3 + shift, 11, len(symbol), "function") in decoded, "wrong function token")
        if large:
            require((9999, 4, len("fn9999"), "function") in decoded, "missing last tokenized function")
    elif method == HINTS:
        require(any("u64" in str(h["label"]) and h["position"]["line"] == shift for h in value), "wrong hint")
    elif method == FOLD:
        require(any(f["startLine"] == 2 and f["endLine"] == 3 for f in value), "wrong fold")


def probe(c, method, params, metric=None):
    key = c.ask("textDocument/" + method, params)
    value = c.get(key)
    if metric:
        c.measure(key, metric)
    return key, value


def warm(c, path, source, kind, target):
    method = ACTION if kind == "fix" else HOVER
    opened = c.change(path, 1, source)
    expected = "parse.named-argument-separator" if kind == "fix" else None
    _, issues = c.published(path, 1, opened, expected)
    if kind == "fix":
        params = {"textDocument": {"uri": path.as_uri()}, "range": issues[0]["range"],
                  "context": {"diagnostics": issues, "only": ["quickfix"]}}
    else:
        params = parameters(path, source, *target)
    key, value = probe(c, method, params)
    if kind == "fix":
        require(value and value[0]["kind"] == "quickfix", "quick fix unavailable")
    else:
        require(value and target[0] in str(value["contents"]), "invalid warm hover")
    c.begin(key)
    return params


def navigation(c, path, params, kind):
    for method in (WARM if kind == "warm" else (TOKENS,) if kind == "large" else (ACTION,)):
        _, value = probe(c, method, params, method)
        if method == ACTION:
            change, = value[0]["edit"]["documentChanges"]
            edit, = change["edits"]
            require(value[0]["kind"] == "quickfix" and change["textDocument"]["uri"] == path.as_uri()
                    and edit["range"] == params["range"] and edit["newText"] == ":=", "invalid quick fix")
        else:
            validate(c, method, value, path, large=kind == "large")


def changed(index):
    # Each version has a distinct declaration row and token width.
    symbol = "value" + "x" * index
    source = "\n" * index + SOURCE.replace("answer", symbol)
    if index == 9:
        source = source.replace("return " + symbol, "return missing")
    return symbol, source


def stream(c, path, mode, interval):
    starts, requests = [], []
    methods = {"mixed": (HINTS, TOKENS, HIGHLIGHTS, HOVER), "cancel": (HOVER,), "plain": ()}[mode]
    for index in range(1, 11):
        symbol, source = changed(index)
        args = parameters(path, source, "missing" if index == 9 else symbol)
        if starts:
            sleep(max(0, (starts[0] + c.origin + interval * (index - 1) - now()) / 1000))
        starts.append(c.change(path, index + 1, source))
        for method in methods:
            key = c.ask("textDocument/" + method, args)
            requests.append((index, method, key))
            if mode == "cancel" and index < 10:
                c.sent[key]["cancel_ms"] = now() - c.origin
                c.send("$/cancelRequest", {"id": key})

    c.row["stream"] = {"synthetic": True, "interval_ms": interval, "versions": 10,
                       "mode": mode, "applied": 0, "superseded": 0, "cancelled": 0}
    c.row["send_intervals_ms"] = [b - a for a, b in zip(starts, starts[1:])]
    diag, _ = c.published(path, 11, starts[-1])
    c.row["metrics_ms"]["last_edit_to_diagnostics"] = diag - starts[-1]
    for index, method, key in requests:
        request = c.sent[key]
        cancelled = "cancel_ms" in request
        value = c.get(key, cancelled)
        stale = index < 10 and request["received_ms"] >= starts[index]
        request["superseded"] = stale
        if cancelled:
            request["cancellation"] = "cancelled" if request["error"] == -32800 else "completed"
        if request["error"] == -32800:
            c.row["stream"]["cancelled"] += 1
        elif stale:
            c.row["stream"]["superseded"] += 1
        else:
            c.row["stream"]["applied"] += 1
            if index != 9:
                validate(c, method, value, path, changed(index)[0], index)
            elif method == HOVER:
                require(not value or "valuex" not in str(value["contents"]), "previous symbol after deletion")
    if requests:
        last = max(c.sent[key]["received_ms"] for _, _, key in requests)
        c.row["metrics_ms"]["last_edit_to_last_reply"] = last - starts[-1]
        c.row["metrics_ms"]["last_edit_to_final_hover"] = c.sent[requests[-1][2]]["received_ms"] - starts[-1]
    for event in c.row["diagnostics"]:
        v = event["version"]
        if v and 2 <= v <= 11 and not event["superseded"]:
            require(event["codes"] == (["type.unknown-name"] if v == 10 else []), "bad current diagnostics")
    for method in (HOVER, DEFINITION, TOKENS):
        key, value = probe(c, method, args, "recovered_" + method)
        validate(c, method, value, path, symbol, 10)
        if method == HOVER:
            c.row["metrics_ms"]["last_edit_to_verified_hover"] = c.sent[key]["received_ms"] - starts[-1]


def recovery(c, path):
    steps = [("delete", SOURCE.replace("answer();", "answ"), "parse.expected-token"),
             ("undo_delete", SOURCE, None), ("paste", generated(1005), None), ("undo_paste", SOURCE, None),
             ("unknown", SOURCE.replace("return answer", "return missing"), "type.unknown-name"),
             ("repair", changed(10)[1], None)]
    for v, (label, text, expected) in enumerate(steps, 2):
        start = c.change(path, v, text)
        end, _ = c.published(path, v, start, expected)
        c.row["metrics_ms"][label] = end - start
    for method in (HOVER, DEFINITION, TOKENS):
        _, value = probe(c, method, parameters(path, text, changed(10)[0]), "recovered_" + method)
        validate(c, method, value, path, changed(10)[0], 10)


def edited_hover(c, path, source, params, target, count=1):
    samples = []
    for version in range(2, count + 2):
        start = c.change(path, version, source + f" // {version}")
        key, value = probe(c, HOVER, params)
        require(value and target[0] in str(value["contents"]), "wrong edited hover")
        stamp, _ = c.published(path, version, start)
        samples.append({"hover_ms": c.sent[key]["received_ms"] - start, "diagnostics_ms": stamp - start,
                        "process": snapshot(c.process)})
    if count > 1:
        c.row["samples"] = samples
    for k in ("hover_ms", "diagnostics_ms"):
        c.row["metrics_ms"]["edit_to_" + k[:-3]] = median(s[k] for s in samples)


def program(name, paths, flags=()):
    return {"name": name, "arguments": [*(str(p) for p in paths), *flags]}


def save(path, text):
    path.write_bytes(text.encode())
    return path


def watched(c, paths):
    c.send("workspace/didChangeWatchedFiles", {"changes": [{"uri": p.as_uri(), "type": 2} for p in paths]})


def workspace(c, directory, paths, dep, shared, case):
    left, right = paths
    code = "import shared:answer;\ni32 main() => answer();"
    for path in paths:
        save(path, code)
        c.change(path, 1, code)
    for path in paths:
        c.published(path, 1, 0)
    args = parameters(left, code, "answer", "=> ")
    key, value = probe(c, HOVER, args)
    require(value and "answer" in str(value["contents"]), "missing shared function")
    c.begin(key)
    metrics = c.row["metrics_ms"]
    if case in ("noise", "save"):
        count = len(c.diagnostics_received)
        if case == "noise":
            paths = [directory / f"unrelated{i}.aoo" for i in range(100)]
            start = now() - c.origin
            watched(c, paths)
        else:
            save(left, code)
            start = now() - c.origin
            c.send("textDocument/didSave", {"textDocument": {"uri": left.as_uri()}})
        key, value = probe(c, HOVER, args)
        require(value and "answer" in str(value["contents"]), "invalid cached result")
        metrics[case + "_to_hover"] = c.sent[key]["received_ms"] - start
        sleep(0.35)
        require(len(c.diagnostics_received) == count, "unexpected diagnostics after unrelated event")
        return
    for dirty in (True, False):
        if case == "switch":
            name = "alone" if dirty else "left"
            start = now() - c.origin
            c.get(c.ask("aoo/selectProgram", {"uri": left.as_uri(), "name": name}))
            expected = "resolve.unknown-module" if dirty else None
            affected = [left]
        else:
            save(dep, shared.replace("answer", "lost") if dirty else shared)
            start = now() - c.origin
            watched(c, [dep])
            expected = "resolve.missing-export" if dirty else None
            affected = paths
        stamps = [c.published(p, 1, start, expected)[0] for p in affected]
        metrics["error" if dirty else "repair"] = max(stamps) - start
    _, value = probe(c, HOVER, args)
    require(value and "answer" in str(value["contents"]), "shared function not restored")


@dataclass(frozen=True)
class Case:
    kind: str
    mode: str = ""
    size: int = 0
    extra: int = 0

    @property
    def name(self):
        if self.kind == "library":
            return f"library-growth-{self.size}-{self.extra}"
        return "-".join(str(x) for x in (self.kind, self.mode, self.size, self.extra) if x)


def cases(family):
    if family == "stages":
        return [Case(family, m) for m in ("small", "medium", "multi", "typing", "cancel", "reopen", "shared")]
    if family == "short":
        return [Case("warm"), Case("fix"), Case("recovery"), Case("edits", "cancel", 80), Case("sources", "bare")]
    if family == "all":
        return [case for group in FAMILIES for case in cases(group)]
    if family == "warm":
        return [Case("warm"), Case("fix")]
    if family == "edits":
        return [Case(family, mode, delay) for delay in (30, 80, 150, 300, 1000)
                for mode in ("plain", "mixed", "cancel")]
    if family == "documents":
        return [Case(family, mode, n, n) for n in (1, 5, 10, 20)
                for mode in ("standalone", "configured")] + [Case(family, "configured", 20, 1)]
    if family == "workspace":
        return [Case(family, case) for case in ("switch", "shared", "noise", "save")]
    if family == "sources":
        return [Case(family, name) for name in ("bare", "std", "hello", "print", "array")]
    if family == "library":
        return [Case(family, "growth", files, declarations)
                for files, declarations in ((1, 1000), (10, 1000), (100, 1000), (500, 1000), (100, 0), (100, 5000))]
    sizes = {"large": (10000,), "lines": (100, 1000, 5000, 10000), "generic": (10, 100, 1000),
             "headers": (100, 1000, 10000), "nested": (30, 100, 300), "stress": (250, 500, 1000),
             "soak": (50,), "recovery": (0,)}
    return [Case(family, size=n) for n in sizes[family]]


def generated(n):
    return SOURCE + "\n" + "\n".join(f"i32 fn{i}(i32 x) => x + 1;" for i in range(5, n))


def fixture(case, directory, installation, executable, row):
    kind, mode, n = case.kind, case.mode, case.size
    path = directory / "main.aoo"
    target = ("answer", "return ")
    source = SOURCE
    files = [path]
    flags = []
    standard = len(list(STD.rglob("*.aoo")))
    if kind == "library" or mode in ("print", "array"):
        # Only the installed-layout executable discovers this private library.
        executable = installation / "bin" / executable.name
        lib = installation / "lib/aoo/std"
        if not executable.exists():
            executable.parent.mkdir()
            shutil.copy2(row["build"]["executable"], executable)
            shutil.copytree(STD, lib)
        growth = lib / "bench"
        if growth.exists():
            shutil.rmtree(growth)
        if kind == "library":
            row.update(extra_std_files=n, extra_std_declarations=case.extra)
            growth.mkdir()
            for i in range(n):
                save(growth / f"bench{i}.aoo", "module std:bench;\n" + "\n".join(
                    f"export i32 extra{j}(i32 x) => x + 1;" for j in range(i, case.extra, n)))
            standard += n
        else:
            path = lib / ("io/print.aoo" if mode == "print" else "container/array.aoo")
            source = path.read_text(encoding="utf-8")
            target = ("print", "export void ") if mode == "print" else ("Array", "export type ")
            files = [path]
            standard -= 1  # The open input is already part of std.
    if mode == "bare" or kind == "headers":
        flags.append("--no-std")
        standard = 0
    if mode == "hello":
        source = (ROOT / "tests/examples/helloworld.aoo").read_text(encoding="utf-8")
        target = ("println", "    ")
    if kind == "fix":
        source = FIX
    elif kind in ("large", "lines"):
        source = generated(n)
    elif kind == "generic":
        source += "\ni32 inc<i32 N>(i32 x) => x + N;\n"
        source += "\n".join(f"i32 fn{i}() => inc<{i}>(1);" for i in range(n))
    elif kind == "headers":
        header = save(directory / "fixture.h", "\n".join(f"int test{i}(int x);" for i in range(n)))
        flags.append(str(header))
        source = 'import "C":test0;\n' + source + "\ni32 foo() => test0(1);"
    elif kind == "nested":
        source += "\ni32 work(i32 x) => " + "(1 + " * n + "x" + ")" * n + ";"
    elif kind == "stress":
        source += "\ni32 work(i32 x) {\n" + "\n".join(f"i32 v{i} = x + {i};" for i in range(n)) + "\nreturn x;\n}"
    elif kind == "documents":
        files.extend(save(directory / f"lib{i}.aoo", f"module lib;\nexport i32 fn{i}() => 42;")
                     for i in range(1, n))
    save(path, source)
    programs = [] if mode == "standalone" else [program("app", files, flags)]
    row.update(expected_inputs=standard + (len(files) if programs else 1), source_bytes=len(source.encode()),
               source_lines=source.count("\n") + 1, open_documents=case.extra if kind == "documents" else 1)
    return path, files, source, target, programs, executable


def staged(mode, directory, options, row):
    """Time a concurrent burst, then audit it against cached and cold final answers."""
    path = directory / "main.aoo"
    source = generated(1000) if mode == "medium" else SOURCE
    programs, others = [], {}
    if mode == "multi":
        for i in range(4):
            text = f"module lib{i}; export i32 item{i}() => {i};"
            others[save(directory / f"lib{i}.aoo", text)] = text
        programs = [program("combined", [path, *others])]
    if mode == "shared":
        dep = save(directory / "shared.aoo", "module shared; export i32 anchor() => 1;")
        source += "\nimport shared:anchor;\ni32 value() => anchor();"
        right = directory / "right.aoo"
        others[right] = "import shared:anchor;\ni32 main() => anchor();"
        programs = [program(p.stem, [p, dep]) for p in (path, right)]
    for p, code in others.items():
        save(p, code)
    save(path, source)
    methods = (DEFINITION, HIGHLIGHTS, HOVER, TOKENS, HINTS, FOLD)
    symbol = "answer" if mode == "shared" else "latest"
    final = source.replace("answer", symbol)
    params = parameters(path, final, symbol)

    def open_others(client):
        for p, code in others.items():
            client.change(p, 1, code)
        for p in others:
            client.published(p, 1, 0)

    def answers(client):
        return {m: probe(client, m, params)[1] for m in methods}

    row["open_documents"] = len(others) + 1
    with session(options.compiler, directory, programs, row, options.timeout) as c:
        open_others(c)
        args = warm(c, path, source, "stages", ("answer", "return "))
        old = []
        if mode in ("typing", "cancel"):
            for v in range(2, 6):
                c.change(path, v, source + f"\n// edit {v}")
                old.append(c.ask("textDocument/hover", args))
                if mode == "cancel":
                    c.send("$/cancelRequest", {"id": old[-1]})
                sleep(0.03)
        version = 6 if old else 2
        if mode == "reopen":
            closed = now() - c.origin
            c.close(path)
            c.published(path, None, closed)
            version = 1
        if mode == "shared":
            save(dep, "module shared;\n/// Updated dependency.\nexport i32 anchor() => 2;")
            start = now() - c.origin
            watched(c, [dep])
            version = 1
        else:
            start = c.change(path, version, final)
        keys = {m: c.ask("textDocument/" + m, params) for m in methods}
        early = {m: c.get(k) for m, k in keys.items()}
        metrics = row["metrics_ms"]
        for method, value in early.items():
            validate(c, method, value, path, symbol)
            metrics[method] = c.sent[keys[method]]["received_ms"] - start
        for key in old:
            value = c.get(key, cancelled=mode == "cancel")
            if value is not None:
                validate(c, HOVER, value, path)
        affected = [path, *others] if mode == "shared" else [path]
        metrics["diagnostics"] = max(c.published(p, version, start)[0] for p in affected) - start
        metrics["stable"] = max(metrics.values())
        row["at_stable"] = snapshot(c.process)
        row["burst"] = keys
        last = answers(c)
        for method in methods:
            if method == TOKENS:
                def decoded(result):
                    data = result["data"]
                    return dict(zip(tokens(data, c.legend), data[4::5]))
                full = decoded(last[method])
                part = decoded(early[method])
                require(all(k in full and full[k] & v == v for k, v in part.items()), "token contradiction")
                row["token_counts"] = [len(part), len(full)]
            else:
                require(early[method] == last[method], f"{method} contradiction")
        if mode == "shared":
            for p, code in ((path, final), (right, others[right])):
                position = parameters(p, code, "anchor", "=> ")
                require("Updated dependency" in str(probe(c, HOVER, position)[1]), "stale dependency")
        row["refresh_after_start"] = [e for e in row.get("refresh_events", []) if e["ms"] >= row["start_ms"]]
        require(all(sum(d["document"] == c.documents[p.as_uri()] and d["version"] == version
                        and d["received_ms"] >= start
                        for d in row["diagnostics"]) == 1 for p in affected), "duplicate publication")

    save(path, final)
    cold = dict(row, requests={}, diagnostics=[], edits=[], log_level="off", refresh_events=[])
    with session(options.compiler, directory, programs, cold, options.timeout) as fresh:
        open_others(fresh)
        warm(fresh, path, final, "stages", (symbol, "return "))
        require(answers(fresh) == last, "final answers differ from fresh process")
    normalized = json.dumps(last, sort_keys=True).replace(directory.as_uri(), "$ROOT")
    row["final_sha256"] = hashlib.sha256(normalized.encode()).hexdigest()


def run(case, options, installation, row):
    level = row["log_level"]
    kind, mode = case.kind, case.mode
    with TemporaryDirectory(dir=SCRATCH) as tmp:
        directory = Path(tmp)
        if kind == "stages":
            return staged(mode, directory, options, row)
        if kind == "workspace":
            paths = [directory / f"{stem}.aoo" for stem in ("left", "right")]
            shared = "module shared; export i32 answer() => 1;"
            dep = save(directory / "shared.aoo", shared)
            programs = [program(p.stem, [p, dep], ["--no-std"]) for p in paths]
            programs.append(program("alone", [paths[0]], ["--no-std"]))
            row.update(open_documents=2, expected_inputs=2, watched_events=100 if mode == "noise" else None)
            with session(options.compiler, directory, programs, row, options.timeout) as c:
                workspace(c, directory, paths, dep, shared, mode)
        else:
            path, files, source, target, programs, exe = fixture(case, directory, installation, options.compiler, row)
            with session(exe, directory, programs, row, options.timeout) as c:
                for other in files[1:row["open_documents"]]:
                    c.change(other, 1, other.read_text(encoding="utf-8"))
                for other in files[1:row["open_documents"]]:
                    c.published(other, 1, 0)
                params = warm(c, path, source, kind, target)
                if kind in ("warm", "fix", "large"):
                    navigation(c, path, params, kind)
                elif kind == "edits":
                    stream(c, path, mode, case.size)
                elif kind == "recovery":
                    recovery(c, path)
                else:
                    edited_hover(c, path, source, params, target, case.size if kind == "soak" else 1)
        if level in ("verbose", "info"):
            counts = [int(x[1]) for line in c.lines if (x := re.search(r"finished programs=1 files=(\d+)", line))]
            row["observed_inputs"] = counts
            expected = {1, 2} if mode == "switch" else {row["expected_inputs"]}
            require(set(counts) == expected, f"expected inputs {sorted(expected)}, observed {sorted(set(counts))}")
            if mode in ("save", "noise"):
                require(not row["server"]["analyses"], "unrelated analysis observed")
                if level == "verbose":
                    require(not row["server"]["invalidations"] and row["server"]["reuse"], "missing snapshot reuse")


def summarize(rows):
    summary = {}
    for name in dict.fromkeys(row["scenario"] for row in rows):
        trials = [r for r in rows if r["scenario"] == name]
        good = [r for r in trials if r["status"] == "ok"]
        series = {}
        for metric in sorted({k for row in good for k in row["metrics_ms"]}):
            values = sorted(r["metrics_ms"][metric] for r in good)
            n = len(values)
            series[metric] = {"n": n, "median": median(values), "p95": values[math.ceil(0.95 * n) - 1] if n >= 20 else None,
                              "maximum": max(values)}
        summary[name] = {"n": len(good), "timeouts": sum(r["status"] == "timeout" for r in trials),
                         "rejected": sum(r["status"] == "rejected" for r in trials), "metrics_ms": series}
    return summary


def identity(exe):
    def git(*args):
        try:
            result = subprocess.run(["git", *args], cwd=ROOT, capture_output=True, timeout=10)
        except (OSError, subprocess.TimeoutExpired):
            return None
        return result.stdout.decode().strip() if result.returncode == 0 else None

    status = git("status", "--porcelain")
    cache = exe.parent / "CMakeCache.txt"
    values = {}
    if cache.is_file():
        values = dict(re.findall(r"^(CMAKE_BUILD_TYPE|CMAKE_CXX_FLAGS_\w+):\w+=(.*)$",
                                 cache.read_text(encoding="utf-8"), re.M))
    config = values.get("CMAKE_BUILD_TYPE")
    with exe.open("rb") as f:
        digest = hashlib.sha256()
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            digest.update(chunk)
    return {"executable": str(exe), "sha256": digest.hexdigest(), "cmake_config": config,
            "cmake_flags": values.get(f"CMAKE_CXX_FLAGS_{config}".upper()),
            "commit": git("rev-parse", "HEAD"), "dirty": bool(status) if status is not None else None,
            "platform": platform.platform(), "python": platform.python_version()}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("compiler", type=Path)
    parser.add_argument("--scenario", action="append", choices=("short", "all", "stress", "stages", *FAMILIES),
                        help="select a family, repeat to combine families")
    parser.add_argument("--repeat", type=int, default=1)
    parser.add_argument("--timeout", type=float, default=45, help="seconds per wait")
    parser.add_argument("--log-level", choices=LEVELS, default="verbose")
    parser.add_argument("--json", type=Path, metavar="PATH")
    args = parser.parse_args()
    args.compiler = args.compiler.resolve()
    if args.json and args.json.resolve() == args.compiler:
        parser.error("JSON output must not overwrite the compiler")
    if not args.compiler.is_file() or not os.access(args.compiler, os.X_OK):
        parser.error("compiler executable not found")
    if args.repeat < 1 or not 0 < args.timeout <= 600:
        parser.error("expected positive repeats and a timeout of at most 600 seconds")
    selected = list(dict.fromkeys(c for family in args.scenario or ["short"] for c in cases(family)))
    build = identity(args.compiler)
    rows = []
    global SCRATCH
    if any(case.kind == "stages" for case in selected):
        SCRATCH = SCRATCH.with_name("LSP-20261220-PQA-5")
    SCRATCH.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=SCRATCH) as tmp:
        for case in selected:
            for i in range(args.repeat):
                row = {"scenario": case.name, "parameters": vars(case), "trial": i + 1, "repeat": args.repeat,
                       "timeout_seconds": args.timeout, "log_level": args.log_level, "build": build, "status": "ok", "shutdown": False,
                       "metrics_ms": {}, "edits": [], "diagnostics": [], "requests": {}, "refreshes": 0,
                       "max_pending": 0, "cpu_ms": None, "server": None, "observed_inputs": None}
                rows.append(row)
                try:
                    run(case, args, Path(tmp), row)
                except (TimeoutError, subprocess.TimeoutExpired):
                    row.update(status="timeout", failure="deadline exceeded")
                except Exception as error:
                    row.update(status="rejected", failure=type(error).__name__)
                    print(case.name, str(error)[:240], file=sys.stderr)
                print(f"{case.name} {i+1}/{args.repeat} {row['status']}", flush=True)
    summary = summarize(rows)
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_bytes(json.dumps({"trials": rows, "summary": summary}, indent=2, allow_nan=False).encode())
    for name, stats in summary.items():
        print(f"{name} n={stats['n']} timeouts={stats['timeouts']} rejected={stats['rejected']}")
        for metric, result in stats["metrics_ms"].items():
            p95 = f"{result['p95']:.3f}" if result["p95"] is not None else "n/a"
            print(f"  {metric} median={result['median']:.3f} p95={p95} max={result['maximum']:.3f} ms")
    return int(any(r["status"] != "ok" for r in rows))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        check_process.stop_children()
        sys.exit(130)