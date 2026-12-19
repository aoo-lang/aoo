"""Exercise the real stdio language server and compare its diagnostics with the CLI."""

from __future__ import annotations

import argparse
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated, task
from test_frontend import RunnerOptions

from lsp_checks.client import Message, frames, Client, server, units, compare
from lsp_checks.diagnostics import unreachable, generic_bodies, structured_diagnostics, type_alias_recovery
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


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    tasks = [
        isolated(subcommand, compiler),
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
        isolated(header_case, compiler),
        isolated(document_structure, compiler),
        isolated(symbol_highlights, compiler),
        isolated(highlight_roles, compiler),
    ]
    if options.jobs == 1:
        checks.run(tasks)
    else:
        serial = {"performance_logs", "scheduled_programs", "concurrent_collection", "watched_inputs", "instantiation_limits"}
        checks.run(check for check in tasks if check[0] not in serial)
        checks.run((check for check in tasks if check[0] in serial), sequential=True)
    checks.finish()
    print("passed stdio lifecycle, CLI parity, standard library, UTF-16, edits, program selection, "
          "disk changes and Clang headers")


if __name__ == "__main__":
    main()