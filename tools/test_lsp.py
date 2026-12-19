"""Exercise the real stdio language server and compare its diagnostics with the CLI."""

from __future__ import annotations

import argparse
from pathlib import Path
from tempfile import TemporaryDirectory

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