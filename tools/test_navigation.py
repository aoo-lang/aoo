"""Test definitions, hovers and decoded semantic tokens from aoo lsp."""

from __future__ import annotations

import argparse
from pathlib import Path
from tempfile import TemporaryDirectory

from test_frontend import RunnerOptions
from lsp_checks.client import Client, Message, server, units

from navigation_checks.aliases import type_aliases, alias_hover_relationships
from navigation_checks.documentation import (
    documentation,
    standard_documentation,
    documentation_lists,
    documentation_program,
    declarations,
    hover_sections,
)
from navigation_checks.expressions import (
    expression_hovers,
    literal_ranges,
    receiver_hovers,
    literal_contexts,
    comptime_mutability,
    string_contexts,
    storage_grants,
)
from navigation_checks.generics import (
    grouped_call_hovers,
    instantiations,
    generic_contexts,
    dependent_members,
    generic_subscripts,
)
from navigation_checks.inlays import (
    hints,
    marked_hints,
    inlay_hints,
    closure_captures,
    generic_inlay_hints,
    branch_inlay_hints,
    invariant_generic_hints,
    partial_instance_hints,
    inlay_refresh,
    standard_inlay_hints,
)
from navigation_checks.instances import (
    generic_reexport_hover,
    sticky_hover_bindings,
    comptime_value_hovers,
    uninstantiated_trait_methods,
    symbolic_generic_hovers,
    HOVER_LIMITS,
    observed_member_targets,
    mixed_instance_operators,
    instance_hover_budget,
    trait_path_and_float_instances,
)
from navigation_checks.modules import programs, top_level_visibility, headers, c_signatures
from navigation_checks.operators import (
    operator_paths,
    destructors,
    operators,
    operator_name_hovers,
    iteration_hovers,
    prefix_operator_hovers,
    comparison_operators,
)
from navigation_checks.packs import (
    pack_colors,
    pack_hovers,
    expansion_labels,
    standard_forwarded_packs,
    computed_packs,
)
from navigation_checks.references import (
    repository,
    edits,
    trait_path_calls,
    members,
    boundaries,
    patterns_and_fields,
    reflection,
    generic_patterns,
    shared_bindings,
    requirements,
    incomplete_types,
)
from navigation_checks.support import (
    Token,
    point,
    span,
    token_map,
    tokens,
    definition,
    hover_text,
    hover,
    check_use,
    MARKDOWN,
    exact,
    hover_sections_text,
)
from navigation_checks.tokens import angle_brackets, colors, control_labels
from navigation_checks.types import (
    field_defaults,
    type_constructor_hovers,
    builtin_types,
    keyword_roles,
    container_contexts,
)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    compiler = parser.parse_args(namespace=RunnerOptions()).executable.resolve()
    repository(compiler)
    with TemporaryDirectory(dir=compiler.parent) as directory:
        root = Path(directory)
        edits(compiler, root)
        members(compiler, root)
        grouped_call_hovers(compiler, root)
        trait_path_calls(compiler, root)
        boundaries(compiler, root)
        patterns_and_fields(compiler, root)
        reflection(compiler, root)
        generic_patterns(compiler, root)
        shared_bindings(compiler, root)
        requirements(compiler, root)
        incomplete_types(compiler, root)
        programs(compiler, root)
        top_level_visibility(compiler, root)
        headers(compiler, root)
        builtin_types(compiler, root)
        field_defaults(compiler, root)
        type_constructor_hovers(compiler, root)
        keyword_roles(compiler, root)
        documentation(compiler, root)
        documentation_program(compiler, root)
        standard_documentation(compiler, root)
        documentation_lists(compiler, root)
        operator_paths(compiler, root)
        destructors(compiler, root)
        declarations(compiler, root)
        instantiations(compiler, root)
        operators(compiler, root)
        operator_name_hovers(compiler, root)
        iteration_hovers(compiler, root)
        prefix_operator_hovers(compiler, root)
        comparison_operators(compiler, root)
        angle_brackets(compiler, root)
        colors(compiler, root)
        expression_hovers(compiler, root)
        literal_ranges(compiler, root)
        comptime_value_hovers(compiler, root)
        receiver_hovers(compiler, root)
        literal_contexts(compiler, root)
        generic_contexts(compiler, root)
        pack_colors(compiler, root)
        pack_hovers(compiler, root)
        control_labels(compiler, root)
        expansion_labels(compiler, root)
        comptime_mutability(compiler, root)
        type_aliases(compiler, root)
        alias_hover_relationships(compiler, root)
        closure_captures(compiler, root)
        dependent_members(compiler, root)
        uninstantiated_trait_methods(compiler, root)
        symbolic_generic_hovers(compiler, root)
        standard_forwarded_packs(compiler, root)
        observed_member_targets(compiler, root)
        mixed_instance_operators(compiler, root)
        instance_hover_budget(compiler, root)
        computed_packs(compiler, root)
        trait_path_and_float_instances(compiler, root)
        string_contexts(compiler, root)
        storage_grants(compiler, root)
        generic_subscripts(compiler, root)
        container_contexts(compiler)
        c_signatures(compiler, root)
        hover_sections(compiler, root)
        generic_reexport_hover(compiler, root)
        sticky_hover_bindings(compiler, root)
        inlay_hints(compiler, root)
        generic_inlay_hints(compiler, root)
        branch_inlay_hints(compiler, root)
        invariant_generic_hints(compiler, root)
        partial_instance_hints(compiler, root)
        inlay_refresh(compiler, root)
        standard_inlay_hints(compiler)
    print("passed definitions, semantic tokens, Markdown and plaintext hover, documentation, instances and operators")


if __name__ == "__main__":
    main()