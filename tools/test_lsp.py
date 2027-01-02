"""Exercise the real stdio language server and compare its diagnostics with the CLI."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
from typing import Any

import check_process
from check_runner import CheckRunner, add_jobs, isolated, task
from test_frontend import RunnerOptions, check

from lsp_checks.client import Message, server
from lsp_checks.completion import (
    completion, completion_contexts, completion_reflection_and_types, completion_rules, cursor_lifecycle, signature_help, single_import_group,
    standard_completion_conditions, trait_method_completion,
)
from navigation_checks.support import Token, definition, hover_text, point, span, token_map
from lsp_checks.diagnostics import (
    compiler_modifier_positions, foreign_argument_edits, empty_compiler_messages, unreachable, discarded_code, generic_bodies, structured_diagnostics, type_alias_recovery,
    trait_query_recovery, dependent_type_recovery, value_if_blocks, trait_variant_names,
)
from lsp_checks.fixes import named_argument_fixes, label_separator_fixes, formatted_brace_fixes, redundant_dup_fixes, trait_import_fixes
from lsp_checks.headers import c_headers, cached_header_dependencies, shared_header_cache, header_case, crt_header_configuration
from lsp_checks.limits import type_depth, instantiation_limits, nesting_recovery
from lsp_checks.memory_layout import memory_layout, same_spelled_layout_instances, unavailable_layouts
from lsp_checks.project_queries import (
    header_references_and_docs, project_lifecycle, project_symbols_and_jumps, rename_modules_and_traits, rename_project, rename_refusals_and_folders,
    rename_spellings, rename_uncertain,
)
from lsp_checks.rename_review import (
    ordinary_header_comments, rename_current_module, rename_discarded_names, rename_generic_destructure_and_outline, rename_handles,
    rename_labels, rename_parameters_and_requirements, rename_reexported_names, rename_std_and_builtins, rename_ignored_code,
)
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
    kept = re.search(r'Delivered id="kept" stage=types analysis=(\d+)', lines)
    check(kept and 'Delivered id="moved" stage=names' in lines, lines)
    obsolete = kept[1]
    check(f"Analysis #{obsolete} abandoned " in lines and f"Analysis #{obsolete} finished " not in lines, lines)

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

    # Retain both the early and final consumers across a document lifetime.
    # Initialize typed navigation first so colors cannot be answered from names.
    with server(compiler, root, programs, capabilities={"workspace": {"semanticTokens": {"refreshSupport": True}}},
                log=log) as client:
        client.open(path, source)
        check(not client.diagnostics(path), "unexpected initial diagnostics")
        initial_refresh = check_process.receive(client.inbox, client.timeout)
        check(isinstance(initial_refresh, dict) and initial_refresh.get("method") == "workspace/semanticTokens/refresh",
              repr(initial_refresh))
        client.reply(initial_refresh)
        old_colors = client.request(tokens, **at)
        client.edit(path, 2, busy)
        client.send(definition, at, "barrier")
        client.send("textDocument/hover", at, "old-hover")
        client.send("textDocument/references", dict(at, context={"includeDeclaration": True}), "old-references")
        client.send(tokens, at, "old-colors")
        first = client.receive()
        check(first["id"] == "barrier", repr(first))
        client.close(path)
        changed = source.replace("answer();", "missing();")
        client.open(path, changed)
        client.send(definition, at, "current-jump")
        client.send(hints, at, "current-cancel")
        client.send("$/cancelRequest", {"id": "current-cancel"})
        expected = {"old-hover", "old-references", "old-colors", "current-jump", "current-cancel"}
        replies = {}
        final = None
        refreshed = False
        while final is None or not refreshed or set(replies) != expected:
            packet = check_process.receive(client.inbox, client.timeout)
            if isinstance(packet, Exception):
                raise packet
            if "method" in packet:
                if packet["method"] == "workspace/semanticTokens/refresh":
                    check(final is not None and not refreshed, repr(packet))
                    refreshed = True
                    client.reply(packet)
                    continue
                check(packet["method"] == "textDocument/publishDiagnostics", repr(packet))
                diagnostics = packet["params"]
                if "version" in diagnostics:
                    check(final is None and diagnostics["version"] == 1, repr(packet))
                    final = diagnostics["diagnostics"]
                continue
            key = packet["id"]
            check(key in expected and key not in replies, repr(packet))
            replies[key] = packet
        check("answer" in str(replies["old-hover"]["result"]), repr(replies))
        check(any(ref["uri"] == dep.as_uri() for ref in replies["old-references"]["result"]), repr(replies))
        check(replies["old-colors"]["result"]["data"][:len(old_colors["data"])] == old_colors["data"], repr(replies))
        check(replies["current-jump"]["result"] is None, repr(replies))
        check(replies["current-cancel"]["error"]["code"] == -32800, repr(replies))
        check(any("missing" in diagnostic["message"] for diagnostic in final), repr(final))
    lines = log.read_text("utf-8")
    stages = dict(re.findall(r'Delivered id="(old-[^"]+)" stage=(\w+)', lines))
    check(stages == {"old-hover": "types", "old-references": "final", "old-colors": "final"}, lines)


def top_level_branch_edits(compiler: Path, root: Path) -> None:
    main = root / "main.aoo"
    left = root / "left.aoo"
    right = root / "right.aoo"
    left.write_text("module left; export i32 answer() => 1;", encoding="utf-8")
    right.write_text("module right; export i32 answer() => 2;", encoding="utf-8")
    source = ('if #build:flag("extra") { import left:answer; }\n'
              'else if #target:os == Windows { import right:answer; }\n'
              'else { import missing:answer; }\n'
              'i32 main() => answer();\n'
              '#target:Os os = #target:os;')
    configuration = [{"name": "app", "arguments": [main.name, left.name, right.name, "--no-std", "--flag", "extra"]}]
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


def statement_and_option_edits(compiler: Path, root: Path) -> None:
    main, lib = root / "main.aoo", root / "lib.aoo"
    source = """import lib:outer;
if #build:option("mode") == "wide" { u16 chosen = 1; }
else { u8 chosen = 1; }
void log(i32 x) {}
void expand(i32... values) { ...'a(log(values'a)); }
void fails(u32~>^ input) { outer(input); }
u8 read() => chosen;
"""
    helper = """module lib;
import std:io:println;
void inner<type T>(T input) { println(f"x{input}y"); }
export void outer<type T>(T input) { inner(input); }
"""
    lib.write_text(helper, encoding="utf8")
    settings = {"name": "app", "arguments": [main.name, lib.name, "--option", "mode=narrow"]}
    with server(compiler, root, [settings]) as client:
        client.open(main, source)
        outer_issue, = client.diagnostics(main)
        check(outer_issue["code"] == "type.constraint", repr(outer_issue))
        assert outer_issue["relatedInformation"][0]["location"]["uri"] == lib.as_uri()
        inner_issue, = client.diagnostics(lib, None)
        check(inner_issue["code"] == "type.constraint" and
              inner_issue["range"] == span(helper, helper.index("{input}") + 1, "input"), repr(inner_issue))

        labels = [source.index("'a("), source.index("'a)")]
        marked = token_map(client, main.as_uri(), source)
        for i, label in enumerate(labels):
            pos = point(source, label)
            check(marked[pos["line"], pos["character"]] == Token("'a", "label", i == 0), repr(marked))
            answer = client.request("textDocument/hover", textDocument={"uri": main.as_uri()}, position=pos)
            check("(label) 'a" in hover_text(answer), repr(answer))
        check(definition(client, main.as_uri(), source, labels[1]) ==
              {"uri": main.as_uri(), "range": span(source, labels[0], "'a")}, "Expansion label does not resolve")
        references = client.request("textDocument/references", textDocument={"uri": main.as_uri()},
                                    position=point(source, labels[0]), context={"includeDeclaration": True})
        check(references == [{"uri": main.as_uri(), "range": span(source, label, "'a")} for label in labels],
              repr(references))

        wide = {"name": "app", "arguments": [main.name, lib.name, "--option", "mode=wide"]}
        client.send("workspace/didChangeConfiguration", {"settings": {"aoo": {"programs": [wide]}}})
        changed = client.diagnostics(main)
        check(any(issue["code"] == "type.mismatch" for issue in changed), repr(changed))
        reader = source.rindex("chosen")
        hover = client.request("textDocument/hover", textDocument={"uri": main.as_uri()}, position=point(source, reader))
        check("u16 chosen" in hover_text(hover), repr(hover))
        edited = source.replace("u32~>^ input", "u8 input").replace("u8 read()", "u16 read()")
        client.pending.clear()
        client.edit(main, 2, edited)
        check(not client.diagnostics(main, 2), "Stale outer instantiation diagnostic")
        check(not client.diagnostics(lib, None), "Stale inner instantiation diagnostic")
        same_file = helper.split("\n", 1)[1] + "void fails(u32~>^ input) { outer(input); }"
        client.edit(main, 3, same_file)
        issue, = client.diagnostics(main, 3)
        check(issue["code"] == "type.constraint" and issue["range"] ==
              span(same_file, same_file.index("{input}") + 1, "input"), repr(issue))

    code = "void call(u8 n) {} void f(u8 n) { call (n); }"
    with server(compiler, root) as client:
        client.open(main, code)
        issue, = client.diagnostics(main)
        gap = span(code, code.index("call (") + len("call"), " ")
        check(issue["code"] == "parse.postfix-adjacency" and issue["range"] == gap, repr(issue))
        args = {"textDocument": {"uri": main.as_uri()}, "range": gap, "context": {"diagnostics": [issue]}}
        fix, = client.request("textDocument/codeAction", **args)
        change, = fix["edit"]["documentChanges"]
        check(change["edits"] == [{"range": gap, "newText": ""}], repr(change))
        client.edit(main, 2, "", gap)
        check(not client.diagnostics(main, 2), "Postfix diagnostic survived applying its edit")
        client.edit(main, 3, code.replace("call (", "call /* remark */ ("))
        commented, = client.diagnostics(main, 3)
        fix = client.request("textDocument/codeAction", **{**args, "range": commented["range"],
                             "context": {"diagnostics": [commented]}})
        check(not fix, repr(fix))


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
        isolated(completion, compiler),
        isolated(single_import_group, compiler),
        isolated(completion_contexts, compiler),
        isolated(completion_reflection_and_types, compiler),
        isolated(completion_rules, compiler),
        isolated(standard_completion_conditions, compiler),
        isolated(trait_method_completion, compiler),
        isolated(signature_help, compiler),
        isolated(cursor_lifecycle, compiler),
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
        isolated(formatted_brace_fixes, compiler),
        isolated(redundant_dup_fixes, compiler),
        isolated(trait_import_fixes, compiler),
        isolated(single_file, compiler),
        isolated(type_depth, compiler),
        isolated(instantiation_limits, compiler),
        isolated(nesting_recovery, compiler),
        task(standard_library, compiler),
        isolated(multiple_files, compiler),
        isolated(c_headers, compiler),
        isolated(crt_header_configuration, compiler),
        isolated(structured_diagnostics, compiler),
        isolated(compiler_modifier_positions, compiler),
        isolated(foreign_argument_edits, compiler),
        isolated(empty_compiler_messages, compiler),
        isolated(unreachable, compiler),
        isolated(discarded_code, compiler),
        isolated(value_if_blocks, compiler),
        isolated(trait_variant_names, compiler),
        isolated(generic_bodies, compiler),
        isolated(type_alias_recovery, compiler),
        isolated(trait_query_recovery, compiler),
        isolated(dependent_type_recovery, compiler),
        isolated(header_case, compiler),
        isolated(document_structure, compiler),
        isolated(rename_project, compiler),
        isolated(rename_spellings, compiler),
        isolated(rename_refusals_and_folders, compiler),
        isolated(rename_uncertain, compiler),
        isolated(rename_modules_and_traits, compiler),
        isolated(project_lifecycle, compiler),
        isolated(rename_std_and_builtins, compiler),
        isolated(rename_current_module, compiler),
        isolated(rename_handles, compiler),
        isolated(rename_discarded_names, compiler),
        isolated(rename_ignored_code, compiler),
        isolated(rename_parameters_and_requirements, compiler),
        isolated(rename_generic_destructure_and_outline, compiler),
        isolated(rename_reexported_names, compiler),
        isolated(rename_labels, compiler),
        isolated(ordinary_header_comments, compiler),
        isolated(memory_layout, compiler),
        isolated(unavailable_layouts, compiler),
        isolated(same_spelled_layout_instances, compiler),
        isolated(project_symbols_and_jumps, compiler),
        isolated(header_references_and_docs, compiler),
        isolated(symbol_highlights, compiler),
        isolated(highlight_roles, compiler),
        isolated(top_level_branch_edits, compiler),
        isolated(statement_and_option_edits, compiler),
        isolated(foreign_modifier_edits, compiler),
    ]
    if options.jobs == 1:
        checks.run(tasks)
    else:
        serial = {"staged_results", "performance_logs", "scheduled_programs", "concurrent_collection", "watched_inputs",
                  "instantiation_limits", "rename_std_and_builtins", "rename_current_module"}
        checks.run(check for check in tasks if check[0] not in serial)
        checks.run((check for check in tasks if check[0] in serial), sequential=True)
    checks.finish()
    print("passed stdio lifecycle, CLI parity, standard library, UTF-16, edits, program selection, "
          "disk changes and Clang headers")


if __name__ == "__main__":
    main()