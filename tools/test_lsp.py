"""Exercise the real stdio language server and compare its diagnostics with the CLI."""

from __future__ import annotations

import argparse
from pathlib import Path
from typing import Any

import check_process
from check_runner import CheckRunner, add_jobs, isolated, task
from test_frontend import RunnerOptions, check

from lsp_checks.client import Message, server
from lsp_checks.diagnostics import unreachable, generic_bodies, structured_diagnostics, type_alias_recovery, dependent_type_recovery
from lsp_checks.fixes import named_argument_fixes, label_separator_fixes
from lsp_checks.headers import c_headers, cached_header_dependencies, shared_header_cache, header_case
from lsp_checks.limits import type_depth, instantiation_limits, nesting_recovery
from lsp_checks.sessions import subcommand, single_file, standard_library, multiple_files
from lsp_checks.symbols import document_structure, symbol_highlights, highlight_roles
from lsp_checks.workspace import (
    watched_inputs,
    performance_logs,
    scheduled_programs,
    shared_program_inputs,
    moved_program_inputs,
    structural_inputs,
    structural_header_events,
    unreported_source_move,
    concurrent_collection,
)


def staged_results(compiler: Path, root: Path) -> None:
    path, dep, log = root / "main.aoo", root / "lib.aoo", root / "stages.log"
    library = "module lib; export i32 answer() => 1;"
    dep.write_bytes(library.encode())
    programs = [{"name": "app", "arguments": [path.name, dep.name, "--no-std"]}]
    source = "import lib:answer;\ni32 main() => answer();\nu64 wide(u32 x) => x;"
    at = {"textDocument": {"uri": path.as_uri()}, "position": {"line": 1, "character": 15},
          "range": {"start": {"line": 0, "character": 0}, "end": {"line": 3, "character": 0}}}
    tokens = "textDocument/semanticTokens/full"
    hints = "textDocument/inlayHint"
    definition = "textDocument/definition"
    with server(compiler, root, programs, log=log) as client:
        client.open(path, source)
        client.send(definition, at, "jump")
        client.send(tokens, at, "colors")
        client.send(hints, at, "hints")
        replies: dict[str, Any] = {}
        while len(replies) < 3:
            packet = client.receive()
            if "id" not in packet:
                client.pending.append(packet["params"])
                continue
            check(packet["id"] not in replies, repr(packet))
            replies[packet["id"]] = packet["result"]
        check(list(replies)[0] == "jump" and replies["jump"]["uri"] == dep.as_uri(), repr(replies))
        check(not client.diagnostics(path), "unexpected diagnostics")
        for key, method in (("colors", tokens), ("hints", hints)):
            check(replies[key] and replies[key] == client.request(method, **at), key)
    lines = log.read_text("utf-8")
    for key, stage in (("jump", "names"), ("colors", "final"), ("hints", "final")):
        check(f'Delivered id="{key}" stage={stage}' in lines, lines)
    check(lines.index("published stage=names") < lines.index("published stage=types") < lines.index("published stage=final"), lines)

    # A resolver use is not enough when the same spelling selects a field.
    dual = ("type Box { public u16 port; }\n"
            "Box make(u16 port) => {port};\n"
            "void visit<type T>(T obj) { for auto field in T:type:fields { auto x = obj.(field); } }")
    with server(compiler, root, programs, log=log) as client:
        client.open(path, dual)
        field = dict(at, position={"line": 1, "character": dual.splitlines()[1].rindex("port")})
        handle = dict(at, position={"line": 2, "character": dual.splitlines()[2].rindex("field")})
        client.send(definition, field, "shorthand")
        client.send("textDocument/documentHighlight", handle, "handle")
        results: dict[str, Any] = {}
        while len(results) < 2:
            packet = client.receive()
            if "id" not in packet:
                client.pending.append(packet["params"])
                continue
            results[packet["id"]] = packet["result"]
        client.diagnostics(path)
        check(results["shorthand"]["range"]["start"]["line"] == 0, repr(results))
        check(results["handle"] == client.request("textDocument/documentHighlight", **handle), repr(results))
    lines = log.read_text("utf-8")
    check(all(f'Delivered id="{key}" stage=types' in lines for key in results), lines)

    # Use the first answer as the barrier, without guessing when the worker started.
    busy = source + "\n" + "\n".join(f"i32 f{i}(i32 x) => x + {i};" for i in range(1000))
    with server(compiler, root, programs, log=log) as client:
        client.open(path, busy)
        client.send(definition, at, "first")
        client.send("textDocument/hover", at, "kept")
        client.send(hints, at, "cancel")
        first = client.receive()
        check(first["id"] == "first" and first["result"]["range"]["start"]["line"] == 0, repr(first))
        client.send("$/cancelRequest", {"id": "cancel"})
        dep.write_bytes(("\n" + library).encode())
        client.send("workspace/didChangeWatchedFiles", {"changes": [{"uri": dep.as_uri(), "type": 2}]})
        client.send(definition, at, "moved")
        packets: dict[str, Message] = {}
        while len(packets) < 3:
            packet = check_process.receive(client.inbox, client.timeout)
            if isinstance(packet, Exception):
                raise packet
            check("id" in packet and packet["id"] not in packets, repr(packet))
            packets[packet["id"]] = packet
        check(packets["cancel"]["error"]["code"] == -32800, repr(packets["cancel"]))
        check("answer" in str(packets["kept"]["result"]), repr(packets["kept"]))
        check(packets["moved"]["result"]["range"]["start"]["line"] == 1, repr(packets["moved"]))
        client.edit(path, 2, source.replace("answer();", "missing();"))
        check(client.request(definition, **at) is None, "previous stage survived the edit")
        check(any("missing" in d["message"] for d in client.diagnostics(path, 2)), "missing final diagnostic")
    lines = log.read_text("utf-8")
    check('Delivered id="kept" stage=final' in lines and 'Delivered id="moved" stage=names' in lines, lines)

    caps = {"workspace": {k: {"refreshSupport": True} for k in ("semanticTokens", "inlayHint")}}
    with server(compiler, root, programs, capabilities=caps, log=log) as client:
        client.open(path, source)
        client.send(tokens, at, "early")
        responses: dict[str, Any] = {}
        refresh: set[str] = set()
        published = False
        while not published or len(responses) < 3:
            packet = check_process.receive(client.inbox, client.timeout)
            if isinstance(packet, Exception):
                raise packet
            method = packet.get("method")
            if method == "textDocument/publishDiagnostics":
                check(not published and not packet["params"]["diagnostics"], repr(packet))
                published = True
            elif method:
                check(method not in refresh, f"refresh loop: {method}")
                refresh.add(method)
                client.reply(packet)
                is_tokens = method == "workspace/semanticTokens/refresh"
                client.send(tokens if is_tokens else hints, at, "full" if is_tokens else "implicit")
            else:
                check(packet["id"] not in responses, repr(packet))
                responses[packet["id"]] = packet["result"]
        check(responses["early"]["data"] and responses["full"] == client.request(tokens, **at), "bad refresh")
        check(responses["implicit"] == client.request(hints, **at), "bad hint refresh")
        check(responses["implicit"][0]["data"]["expression"] == {
            "start": {"line": 2, "character": 19}, "end": {"line": 2, "character": 20}
        }, repr(responses["implicit"]))

        # A whitespace edit must not temporarily replace typed tokens with names.
        for version, text in ((2, "\n" + source), (3, source)):
            client.edit(path, version, text)
            key = f"edit-{version}"
            client.send(tokens, at, key)
            seen: set[str | None] = set()
            edited: object = None
            while len(seen) < 4:
                packet = check_process.receive(client.inbox, client.timeout)
                if isinstance(packet, Exception):
                    raise packet
                method = packet.get("method")
                check(method not in seen, repr(packet))
                seen.add(method)
                if method == "textDocument/publishDiagnostics":
                    check(packet["params"]["version"] == version and not packet["params"]["diagnostics"], repr(packet))
                elif method:
                    check(method in ("workspace/semanticTokens/refresh", "workspace/inlayHint/refresh"), repr(packet))
                    client.reply(packet)
                else:
                    check(packet["id"] == key, repr(packet))
                    edited = packet["result"]
            check(edited == client.request(tokens, **at), "partial tokens after edit")
    lines = log.read_text("utf-8")
    check('Delivered id="early" stage=names' in lines, "semantic tokens waited for types")
    for version in (2, 3):
        check(f'Delivered id="edit-{version}" stage=types' in lines, lines)


def top_level_branch_edits(compiler: Path, root: Path) -> None:
    main = root / "main.aoo"
    left = root / "left.aoo"
    right = root / "right.aoo"
    left.write_text("module left; export i32 answer() => 1;", encoding="utf-8")
    right.write_text("module right; export i32 answer() => 2;", encoding="utf-8")
    source = ('if #build:option("extra") { import left:answer; }\n'
              'else if #target:os == Windows { import right:answer; }\n'
              'else { import missing:answer; }\n'
              'i32 main() => answer();\n'
              '#target:Os os = #target:os;')
    configuration = [{"name": "app", "arguments": [main.name, left.name, right.name, "--no-std", "--build-option", "extra"]}]
    with server(compiler, root, configuration) as client:
        client.open(main, source)
        at = {"textDocument": {"uri": main.as_uri()}, "position": {"line": 3, "character": 16}}
        builtin = {"textDocument": {"uri": main.as_uri()}, "position": {"line": 4, "character": 9}}
        for version, selected in ((1, left), (2, right), (3, left)):
            if version > 1:
                client.edit(main, version, source if version == 3 else source.replace('"extra"', '"unset"'))
            check(not client.diagnostics(main, version), "Unexpected diagnostics while selecting the branch")
            definition = client.request("textDocument/definition", **at)
            check(definition["uri"] == selected.as_uri(), repr(definition))
        check(not client.request("textDocument/definition", **builtin), "Compiler-provided enum has a source definition")


def foreign_modifier_edits(compiler: Path, root: Path) -> None:
    path = root / "modifier.aoo"
    modifier = "#vendor:more:hint(any -> [unknown tokens])"
    plain = "i32 answer() => 42;\ni32 main() => answer();"
    changed = f"{modifier} {plain}"
    with server(compiler, root) as client:
        client.open(path, plain)
        check(not client.diagnostics(path), "Plain declaration reported a diagnostic")
        client.edit(path, 2, changed)
        items = client.diagnostics(path, 2)
        check(len(items) == 1, repr(items))
        warning = items[0]
        check(warning["code"] == "parse.ignored-compiler-identifier" and warning["severity"] == 2 and warning["tags"] == [1]
              and warning["range"] == {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": len(modifier)}}, repr(warning))
        at = {"textDocument": {"uri": path.as_uri()}, "position": {"line": 1, "character": 15}}
        definition = client.request("textDocument/definition", **at)
        check(definition["uri"] == path.as_uri() and definition["range"]["start"] == {"line": 0, "character": len(modifier) + 5}, repr(definition))
        client.edit(path, 3, plain)
        check(not client.diagnostics(path, 3), "Ignored modifier warning survived deletion")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    tasks = [
        isolated(subcommand, compiler),
        isolated(staged_results, compiler),
        isolated(performance_logs, compiler),
        isolated(scheduled_programs, compiler),
        isolated(shared_program_inputs, compiler),
        isolated(moved_program_inputs, compiler),
        isolated(structural_inputs, compiler),
        isolated(structural_header_events, compiler),
        isolated(unreported_source_move, compiler),
        isolated(concurrent_collection, compiler),
        isolated(watched_inputs, compiler),
        isolated(cached_header_dependencies, compiler),
        isolated(shared_header_cache, compiler),
        isolated(named_argument_fixes, compiler),
        isolated(label_separator_fixes, compiler),
        isolated(single_file, compiler),
        isolated(type_depth, compiler),
        isolated(instantiation_limits, compiler),
        isolated(nesting_recovery, compiler),
        task(standard_library, compiler),
        isolated(multiple_files, compiler),
        isolated(c_headers, compiler),
        isolated(structured_diagnostics, compiler),
        isolated(unreachable, compiler),
        isolated(generic_bodies, compiler),
        isolated(type_alias_recovery, compiler),
        isolated(dependent_type_recovery, compiler),
        isolated(header_case, compiler),
        isolated(document_structure, compiler),
        isolated(symbol_highlights, compiler),
        isolated(highlight_roles, compiler),
        isolated(top_level_branch_edits, compiler),
        isolated(foreign_modifier_edits, compiler),
    ]
    if options.jobs == 1:
        checks.run(tasks)
    else:
        serial = {"staged_results", "performance_logs", "scheduled_programs", "concurrent_collection", "watched_inputs", "instantiation_limits"}
        checks.run(check for check in tasks if check[0] not in serial)
        checks.run((check for check in tasks if check[0] in serial), sequential=True)
    checks.finish()
    print("passed stdio lifecycle, CLI parity, standard library, UTF-16, edits, program selection, "
          "disk changes and Clang headers")


if __name__ == "__main__":
    main()