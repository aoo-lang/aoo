"""Test definitions, hovers and decoded semantic tokens from aoo lsp."""

from __future__ import annotations

import argparse
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated, task
from test_frontend import RunnerOptions

from navigation_checks.aliases import type_aliases, alias_hover_relationships
from navigation_checks.branch_members import (
    branch_member_parity,
    branch_member_conditions,
    branch_member_disagreement,
    branch_parameter_candidates,
    branch_projected_receivers,
    branch_other_receivers,
    branch_if_declaration_receivers,
    branch_if_declaration_fallback,
    standard_branch_members,
)
from navigation_checks.condition_members import (
    condition_disagreement,
    condition_patterns,
    navigation_conditions,
    standard_condition_members,
)
from navigation_checks.requirements import requirement_navigation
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
from navigation_checks.implementation_parameters import (
    implementation_target_parameters,
    implementation_instance_hovers,
    implicit_trait_self,
    standard_implementation_parameters,
    standard_implementation_instance_hover,
)
from navigation_checks.inlays import (
    inlay_hints,
    closure_captures,
    generic_inlay_hints,
    branch_inlay_hints,
    pending_branch_inlay_hints,
    invariant_generic_hints,
    partial_instance_hints,
    inlay_refresh,
    standard_inlay_hints,
)
from navigation_checks.inlay_names import visible_inlay_type_names
from navigation_checks.module_variables import module_and_variable
from navigation_checks.type_tokens import empty_fold_navigation, type_tokens
from navigation_checks.instances import (
    generic_reexport_hover,
    sticky_hover_bindings,
    comptime_value_hovers,
    uninstantiated_trait_methods,
    symbolic_generic_hovers,
    observed_member_targets,
    mixed_instance_operators,
    condition_keywords,
    dependent_receiver_operators,
    fixed_receiver_operators,
    instance_hover_budget,
    trait_path_and_float_instances,
)
from navigation_checks.modules import programs, top_level_visibility, headers, c_signatures
from navigation_checks.operators import (
    end_operator,
    operator_paths,
    destructors,
    operators,
    operator_name_hovers,
    iteration_hovers,
    prefix_operator_hovers,
    comparison_operators,
)
from navigation_checks.packs import (
    element_pack_hovers,
    forwarded_pack_hovers,
    pack_colors,
    pack_hovers,
    separate_pack_parameter_hovers,
    signature_expansion_hovers,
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
    compiler_identifiers,
    enum_body_order_navigation,
    target_enum_navigation,
    patterns_and_fields,
    reflection,
    generic_patterns,
    shared_bindings,
    requirements,
    incomplete_types,
)
from navigation_checks.reflection_hovers import (
    reflection_conditions,
    reflection_declarations,
    reflection_instances,
    reflection_pack_lengths,
    reflection_type_results,
    standard_reflection_lengths,
)
from navigation_checks.tokens import angle_brackets, colors, control_labels, formatted_delimiters
from navigation_checks.types import (
    field_defaults,
    type_constructor_hovers,
    builtin_types,
    keyword_roles,
    default_placeholders,
    expanded_defaults,
    container_contexts,
)
from navigation_checks.variant_names import (
    colliding_patterns,
    dependent_variant_contexts,
    discarded_variant_contexts,
    pending_branch_variant_contexts,
    staged_pattern_names,
    unopened_pattern_references,
    variant_contexts,
)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=RunnerOptions())
    compiler = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    checks.run([
        task(repository, compiler),
        isolated(edits, compiler),
        isolated(members, compiler),
        isolated(branch_member_parity, compiler),
        isolated(branch_member_conditions, compiler),
        isolated(branch_member_disagreement, compiler),
        isolated(condition_disagreement, compiler),
        isolated(condition_patterns, compiler),
        isolated(navigation_conditions, compiler),
        isolated(standard_condition_members, compiler),
        isolated(branch_parameter_candidates, compiler),
        isolated(branch_projected_receivers, compiler),
        isolated(branch_other_receivers, compiler),
        isolated(branch_if_declaration_receivers, compiler),
        isolated(branch_if_declaration_fallback, compiler),
        isolated(standard_branch_members, compiler),
        isolated(implementation_target_parameters, compiler),
        isolated(implicit_trait_self, compiler),
        isolated(standard_implementation_parameters, compiler),
        isolated(implementation_instance_hovers, compiler),
        isolated(standard_implementation_instance_hover, compiler),
        isolated(grouped_call_hovers, compiler),
        isolated(trait_path_calls, compiler),
        isolated(boundaries, compiler),
        isolated(patterns_and_fields, compiler),
        isolated(variant_contexts, compiler),
        isolated(dependent_variant_contexts, compiler),
        isolated(discarded_variant_contexts, compiler),
        isolated(pending_branch_variant_contexts, compiler),
        isolated(colliding_patterns, compiler),
        isolated(staged_pattern_names, compiler),
        isolated(unopened_pattern_references, compiler),
        isolated(reflection, compiler),
        isolated(reflection_declarations, compiler),
        isolated(reflection_instances, compiler),
        isolated(reflection_conditions, compiler),
        isolated(reflection_pack_lengths, compiler),
        isolated(reflection_type_results, compiler),
        isolated(standard_reflection_lengths, compiler),
        isolated(compiler_identifiers, compiler),
        isolated(enum_body_order_navigation, compiler),
        isolated(target_enum_navigation, compiler),
        isolated(generic_patterns, compiler),
        isolated(shared_bindings, compiler),
        isolated(requirements, compiler),
        isolated(requirement_navigation, compiler),
        isolated(incomplete_types, compiler),
        isolated(programs, compiler),
        isolated(top_level_visibility, compiler),
        isolated(headers, compiler),
        isolated(builtin_types, compiler),
        isolated(field_defaults, compiler),
        isolated(type_constructor_hovers, compiler),
        isolated(keyword_roles, compiler),
        isolated(default_placeholders, compiler),
        isolated(expanded_defaults, compiler),
        isolated(formatted_delimiters, compiler),
        isolated(documentation, compiler),
        isolated(documentation_program, compiler),
        isolated(standard_documentation, compiler),
        isolated(documentation_lists, compiler),
        isolated(operator_paths, compiler),
        isolated(end_operator, compiler),
        isolated(destructors, compiler),
        isolated(declarations, compiler),
        isolated(instantiations, compiler),
        isolated(operators, compiler),
        isolated(operator_name_hovers, compiler),
        isolated(iteration_hovers, compiler),
        isolated(prefix_operator_hovers, compiler),
        isolated(comparison_operators, compiler),
        isolated(angle_brackets, compiler),
        isolated(colors, compiler),
        isolated(expression_hovers, compiler),
        isolated(literal_ranges, compiler),
        isolated(comptime_value_hovers, compiler),
        isolated(receiver_hovers, compiler),
        isolated(literal_contexts, compiler),
        isolated(generic_contexts, compiler),
        isolated(pack_colors, compiler),
        isolated(pack_hovers, compiler),
        isolated(element_pack_hovers, compiler),
        isolated(separate_pack_parameter_hovers, compiler),
        isolated(signature_expansion_hovers, compiler),
        isolated(forwarded_pack_hovers, compiler),
        isolated(control_labels, compiler),
        isolated(expansion_labels, compiler),
        isolated(comptime_mutability, compiler),
        isolated(type_aliases, compiler),
        isolated(alias_hover_relationships, compiler),
        isolated(closure_captures, compiler),
        isolated(dependent_members, compiler),
        isolated(uninstantiated_trait_methods, compiler),
        isolated(symbolic_generic_hovers, compiler),
        isolated(standard_forwarded_packs, compiler),
        isolated(observed_member_targets, compiler),
        isolated(mixed_instance_operators, compiler),
        isolated(condition_keywords, compiler),
        isolated(fixed_receiver_operators, compiler),
        isolated(dependent_receiver_operators, compiler),
        isolated(instance_hover_budget, compiler),
        isolated(computed_packs, compiler),
        isolated(trait_path_and_float_instances, compiler),
        isolated(string_contexts, compiler),
        isolated(storage_grants, compiler),
        isolated(generic_subscripts, compiler),
        task(container_contexts, compiler),
        isolated(c_signatures, compiler),
        isolated(hover_sections, compiler),
        isolated(generic_reexport_hover, compiler),
        isolated(sticky_hover_bindings, compiler),
        isolated(inlay_hints, compiler),
        isolated(visible_inlay_type_names, compiler),
        isolated(module_and_variable, compiler),
        isolated(type_tokens, compiler),
        isolated(empty_fold_navigation, compiler),
        isolated(generic_inlay_hints, compiler),
        isolated(branch_inlay_hints, compiler),
        isolated(pending_branch_inlay_hints, compiler),
        isolated(invariant_generic_hints, compiler),
        isolated(partial_instance_hints, compiler),
        isolated(inlay_refresh, compiler),
        task(standard_inlay_hints, compiler),
    ])
    checks.finish()
    print("passed definitions, semantic tokens, Markdown and plaintext hover, documentation, instances and operators")


if __name__ == "__main__":
    main()