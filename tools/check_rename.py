"""Audit independent renames in tools/run programs that compile without std."""

from __future__ import annotations

import argparse
from collections import Counter
from collections.abc import Iterator
import json
from pathlib import Path
from tempfile import TemporaryDirectory

import check_process
from check_runner import CheckRunner, DISABLE_UNUSED, add_jobs, task
from lsp_checks.client import Client, Message, server, units
from test_frontend import check


ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
REFLECTION = (
    "run/reflection_origins.aoo", "run/reflection_origin_library.aoo", "run/reflection_origin_facade.aoo",
    "run/reflection_origin_c.aoo", "fixtures/c-interop.h",
)
EXTRA_INPUTS = {
    "c_answer": ("fixtures/c/answer.h", "-I", "fixtures/c", "-DWITH_ANSWER"),
    "c_callbacks": ("fixtures/c/callbacks.h",),
    "c_dll_addresses": ("fixtures/c/dll_data.h",),
    "c_empty_parentheses": ("fixtures/c/empty_parentheses.h",),
    "c_static_addresses": ("fixtures/c/static_address.h",),
    "c_strlen": ("fixtures/c/strings.h",),
    "completeness_c": ("fixtures/c/completeness.h",),
    "file_failures_api": ("run/file_failures.h",),
    "reflection_field_defaults": ("fixtures/c-interop.h",),
    "target_branches": ("fixtures/top_level_if.h",),
    **dict.fromkeys(("callable_allocation_failure", "callable_runtime_c", "function_trait_closures",
                     "iterator_adapter_allocations", "iterator_allocation_failure", "iterator_allocations"),
                    ("run/callable_allocator.h",)),
    **dict.fromkeys(("trait_intersection", "trait_intersection_lib"), ("run/trait_intersection.aoo", "run/trait_intersection_lib.aoo")),
    **dict.fromkeys(("trait_order_client", "trait_order_library"), ("run/trait_order_client.aoo", "run/trait_order_library.aoo")),
    **dict.fromkeys(("reflection_origins", "reflection_origin_library", "reflection_origin_facade", "reflection_origin_c"), REFLECTION),
}
ANNOTATIONS = {"workspace": {"workspaceEdit": {"changeAnnotationSupport": {}}},
               "textDocument": {"rename": {"honorsChangeAnnotations": True}}}


def spellings(node: object) -> Iterator[Message]:
    if isinstance(node, list):
        for item in node:
            yield from spellings(item)
    elif isinstance(node, dict):
        if {"at", "symbol"} == node.keys():
            yield node["at"]["source"]
        else:
            for child in node.values():
                yield from spellings(child)


def declarations(ast: Message, names: Message) -> dict[int, int]:
    file = ast["fileID"]
    uses = {(use["begin"], use["end"]) for use in names["uses"]}
    bindings = {(binding["begin"], binding["end"]) for use in names["uses"]
                if (binding := use.get("binding")) and binding["fileID"] == file}
    return {site["begin"]: site["end"] for site in spellings(ast) if site["fileID"] == file
            and ((site["begin"], site["end"]) not in uses or (site["begin"], site["end"]) in bindings)}


def request(client: Client, path: Path, line: int, column: int, new_name: str) -> Message:
    client.send("textDocument/rename", {"textDocument": {"uri": path.as_uri()},
                "position": {"line": line, "character": column}, "newName": new_name}, "audit")
    while True:
        reply = check_process.receive(client.inbox, client.timeout)
        if isinstance(reply, Exception):
            raise reply
        if reply.get("method") == "textDocument/publishDiagnostics":
            continue
        check(reply.get("id") == "audit", repr(reply))
        return reply


def audit(compiler: Path, path: Path, scratch: Path) -> Message:
    inputs = [str(path), "--no-std"]
    for argument in EXTRA_INPUTS.get(path.stem, ()):
        if argument.startswith("-"):
            inputs.append(argument)
        elif path != TOOLS / argument:
            inputs.append(str(TOOLS / argument))
    sibling = path.with_suffix(".h")
    if sibling.is_file():
        inputs.append(str(sibling))
    with TemporaryDirectory(dir=scratch) as temp:
        output = Path(temp)
        ast, names, mir = (output / stage for stage in ("ast", "names", "mir"))
        compiled = check_process.run([compiler, *DISABLE_UNUSED, *inputs, "--emit", f"ast={ast}",
                                      "--emit", f"names={names}", "--emit", f"mir={mir}"],
                                     capture_output=True, timeout=60)
        label = path.relative_to(ROOT).as_posix()
        if compiled.returncode:
            diagnostics = compiled.stderr.decode("utf-8", errors="replace").splitlines()
            reasons = [line for line in diagnostics if "error" in line.lower()]
            return {"file": label, "excluded": reasons or diagnostics}
        syntax = next(row for line in ast.read_text("utf-8").splitlines()[1:]
                      if (row := json.loads(line)).get("file") and Path(row["file"]) == path)
        resolved = next(row for line in names.read_text("utf-8").splitlines()[1:]
                        if (row := json.loads(line)).get("fileID") == syntax["fileID"])
    data = path.read_bytes().removeprefix(b"\xef\xbb\xbf")
    source = data.decode("utf-8")
    prefix = "renameAudit"
    while prefix in source:
        prefix += "_"
    counts: Counter[str] = Counter()
    refusals = []
    with server(compiler, ROOT, [{"name": path.stem, "arguments": inputs}], capabilities=ANNOTATIONS) as client:
        client.open(path, source)
        for offset, end in sorted(declarations(syntax, resolved).items()):
            name = data[offset:end].decode("utf-8")
            if not name.isidentifier() or name == "self":
                continue
            preceding = data[:offset]
            line, column = preceding.count(b"\n"), units(preceding.rsplit(b"\n", 1)[-1].decode("utf-8"))
            reply = request(client, path, line, column, f"{prefix}{offset}")
            if error := reply.get("error"):
                counts["refused"] += 1
                refusals.append({"line": line + 1, "column": column + 1, "name": name, "reason": error["message"]})
            else:
                edit = reply.get("result")
                check(edit and edit.get("documentChanges"), repr(reply))
                counts["confirmation" if edit.get("changeAnnotations") else "success"] += 1
    return {"file": label, "counts": dict(counts), "refusals": refusals}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--scratch", type=Path, required=True)
    parser.add_argument("--json", type=Path)
    add_jobs(parser)
    options = parser.parse_args()
    compiler = options.executable.resolve(strict=True)
    checks = CheckRunner(options.jobs)
    files = sorted((ROOT / "tools/run").glob("*.aoo"))
    with TemporaryDirectory(dir=options.scratch) as work:
        rows = checks.run(task(audit, compiler, source, Path(work), label=source.name) for source in files)
    checks.finish()
    totals: Counter[str] = Counter()
    for row in rows:
        if "excluded" in row:
            totals["excluded"] += 1
            continue
        totals["programs"] += 1
        totals.update(row["counts"])
        for item in row["refusals"]:
            print(f'{row["file"]}:{item["line"]}:{item["column"]} {item["name"]}: {item["reason"]}')
    print(", ".join(f"{key}={totals[key]}" for key in ("programs", "success", "confirmation", "refused", "excluded")))
    if options.json:
        options.json.write_text(json.dumps({"totals": dict(totals), "programs": rows}, ensure_ascii=False, indent=2), "utf-8")


if __name__ == "__main__":
    main()