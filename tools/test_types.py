"""Check the program type table, function signatures and contextual expression types."""

import argparse
from pathlib import Path
from typing import cast

from check_runner import CheckRunner, add_jobs, isolated, task
from stage_schema import records
from test_deferred_checks import deferred_checks
from test_frontend import check, diagnostics, run
from test_grouped_calls import grouped_call_types
from test_modules import write

from type_checks.aliases import check_dependent_value_arguments, check_type_aliases
from type_checks.calls import check_lambda_comptime, check_defaults, check_callable_values
from type_checks.checker_leftovers import check_recursive_type_arguments, check_unreachable_break_values
from type_checks.completeness import (
    check_callable_expansion_deduction, check_dependent_branch_inputs, check_generic_binding_conditions,
    check_generic_implementation_modules, check_generic_trait_fields, check_independent_definition_names,
    check_independent_runtime_declaration_conditions, check_nested_implementation_patterns, check_nested_layouts,
    check_nested_implementation_packs, check_query_failures_in_declaration_conditions, check_runtime_compiler_modifiers,
    check_runtime_path_branches,
    check_trait_field_instance_sites,
    check_noreturn_constructs, check_parameter_blocks, check_implementation_definitions, check_duplicate_implementations,
    check_object_size_uses, check_trait_condition_cycles, check_independent_implementation_conditions, check_noreturn_field_aliases,
)
from type_checks.completeness_values import (
    check_array_branch_lengths, check_compiler_diagnostics, check_comptime_use_points, check_contextual_trial_paths, check_enum_equality_cache,
    check_generic_compile_time_errors, check_independent_projections, check_independent_type_errors, check_pack_use_points,
    check_parametric_address_diagnostics, check_sequence_comparison_context, check_target_values, check_value_completeness,
)
from type_checks.deferred_types import check_dependent_types, check_reflection_type_completion
from type_checks.dump import Dump
from type_checks.instances import (
    check_nominal_types,
    check_type_depth,
    instantiation_limit_checks,
    check_generic_instances,
    check_comptime_conditions,
)
from type_checks.interop import check_c_keyword_types, check_c_arguments
from type_checks.literals import (
    check_builtin_primitives,
    check_comptime_value_spelling,
    check_string_slice_lengths,
    check_known_string_slices,
    check_void_types,
    check_exact_values,
    check_numeric_corpus,
)
from type_checks.operators import (
    check_character_comparisons,
    check_comparison_trial_isolation,
    check_contextual_operators,
    check_end_operator,
    check_operator_operand_diagnostics,
    check_builtin_operator_lookup,
    check_nested_operators,
    check_nested_contextual_operators,
    check_contextual_comparisons,
    check_missing_operand_context,
    check_nested_comparisons_and_lambdas,
    check_operator_paths,
    check_trait_operators,
)
from type_checks.packs import check_parameter_packs, check_pack_calls, check_field_packs, check_alias_pack_distribution
from type_checks.dependent_variants import (
    check_compile_time_match_patterns, check_dependent_variants, check_pack_variant_names,
    check_selected_value_if_sources, check_value_if_variant_names, check_variant_handle_sources,
    check_variant_operands, parametric_branch_checks,
)
from type_checks.value_if_blocks import (
    check_nested_break_values, check_selected_compiler_errors, check_value_if_blocks, check_value_if_diagnostics,
)
from type_checks.void_mutable_views import check_void_mutable_views
from type_checks.void_declarations import (
    dependent_void_declarations, void_conditional_unwrap, void_unwrap_runtime, written_void_declarations,
)
from type_checks.reflection import check_reflection_errors, check_reflection_expansion_literals, check_reflection_records
from type_checks.rules import (
    type_cases,
    check_audited_examples,
    check_lowering_inputs,
    check_containers,
    check_variant_context,
    binding_pattern_checks,
    check_redundant_casts,
    check_control_flow,
)
from type_checks.traits import (
    check_traits,
    check_trait_rules,
    check_trait_path_calls,
    check_trait_instances,
    check_trait_specialization,
)


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def check_cross_file_types(executable: Path, root: Path) -> None:
    lib = write(root, "lib.aoo", "module lib; export type Byte = u8; export Byte id(Byte x) => x;")
    provider = write(root, "global.aoo", "module data; export auto n = 255u8;")
    consumer = write(root, "consumer.aoo", "import data:n; auto m = n; u8 read() => m;")
    for order in ((provider, consumer), (consumer, provider)):
        result = run(executable, "--emit", "types", *order)
        check(result.returncode == 0, result.stderr.decode())
        file = next(f for f in (cast(Dump, row) for row in records("types", result.stdout))
                    if f["file"] == str(consumer))
        types = {entry["id"]: entry["spelling"] for entry in file["types"]}
        check(all(types[e["type"]] == "u8" for e in file["expressions"]), "cross-file auto lost its type")
    for number in (255, 300):
        source = f"import lib:id; u8 use() => id({number});"
        user = write(root, "user.aoo", source)
        for order in ((user, lib), (lib, user)):
            result = run(executable, "--emit", "types", *order)
            errors = diagnostics(result)
            expected = [] if number == 255 else [(str(user), source.index("300") + 1, "type.literal-range")]
            check([(p, c, code) for p, _, c, _, _, code in errors] == expected, result.stderr.decode())
            files = [cast(Dump, row) for row in records("types", result.stdout)]
            file = next(f for f in files if f["file"] == str(user))
            if number == 255:
                types = {entry["id"]: entry["spelling"] for entry in file["types"]}
                typed = {source[e["begin"]:e["end"]]: types[e["type"]] for e in file["expressions"]}
                check(typed["255"] == typed["id(255)"] == "u8", "alias or expected type lost")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    executable = options.executable.resolve()
    checks = CheckRunner(options.jobs)
    checks.run([
        *deferred_checks(executable),
        isolated(check_dependent_types, executable),
        task(check_reflection_type_completion, executable),
        task(check_reflection_errors, executable),
        task(check_reflection_expansion_literals, executable),
        isolated(check_reflection_records, executable),
        task(grouped_call_types, executable),
        task(check_control_flow, executable),
        task(check_builtin_primitives, executable),
        task(check_comptime_value_spelling, executable),
        task(check_parameter_packs, executable),
        task(check_pack_calls, executable),
        task(check_alias_pack_distribution, executable),
        task(check_value_if_variant_names, executable),
        task(check_selected_value_if_sources, executable),
        *parametric_branch_checks(executable),
        task(check_compile_time_match_patterns, executable),
        task(check_variant_handle_sources, executable),
        task(check_dependent_variants, executable),
        task(check_variant_operands, executable),
        task(check_pack_variant_names, executable),
        task(check_selected_compiler_errors, executable),
        task(check_value_if_blocks, executable),
        task(check_value_if_diagnostics, executable),
        task(check_nested_break_values, executable),
        task(check_unreachable_break_values, executable),
        task(check_recursive_type_arguments, executable),
        task(check_void_mutable_views, executable),
        task(written_void_declarations, executable),
        task(dependent_void_declarations, executable),
        task(void_conditional_unwrap, executable),
        isolated(void_unwrap_runtime, executable),
        task(check_field_packs, executable),
        *type_cases(executable),
        task(check_type_depth, executable),
        *instantiation_limit_checks(executable),
        task(check_containers, executable),
        task(check_variant_context, executable),
        *binding_pattern_checks(executable),
        task(check_lambda_comptime, executable),
        task(check_callable_values, executable),
        task(check_type_aliases, executable),
        task(check_dependent_value_arguments, executable),
        task(check_defaults, executable),
        task(check_audited_examples, executable),
        task(check_lowering_inputs, executable),
        task(check_void_types, executable),
        task(check_redundant_casts, executable),
        task(check_string_slice_lengths, executable),
        task(check_known_string_slices, executable),
        task(check_exact_values, executable),
        task(check_operator_paths, executable),
        task(check_end_operator, executable),
        task(check_numeric_corpus, executable),
        task(check_c_arguments, executable),
        isolated(check_c_keyword_types, executable),
        isolated(check_nominal_types, executable),
        isolated(check_trait_operators, executable),
        isolated(check_traits, executable),
        isolated(check_trait_rules, executable),
        task(check_trait_path_calls, executable),
        task(check_contextual_operators, executable),
        task(check_operator_operand_diagnostics, executable),
        task(check_builtin_operator_lookup, executable),
        task(check_nested_operators, executable),
        task(check_nested_contextual_operators, executable),
        task(check_contextual_comparisons, executable),
        task(check_character_comparisons, executable),
        task(check_comparison_trial_isolation, executable),
        task(check_missing_operand_context, executable),
        task(check_nested_comparisons_and_lambdas, executable),
        isolated(check_trait_instances, executable),
        task(check_trait_specialization, executable),
        task(check_noreturn_constructs, executable),
        task(check_parameter_blocks, executable),
        task(check_implementation_definitions, executable),
        task(check_duplicate_implementations, executable),
        task(check_object_size_uses, executable),
        task(check_trait_condition_cycles, executable),
        task(check_independent_implementation_conditions, executable),
        task(check_noreturn_field_aliases, executable),
        task(check_nested_layouts, executable),
        task(check_nested_implementation_patterns, executable),
        isolated(check_generic_implementation_modules, executable),
        task(check_generic_trait_fields, executable),
        task(check_runtime_compiler_modifiers, executable),
        task(check_dependent_branch_inputs, executable),
        task(check_generic_binding_conditions, executable),
        task(check_runtime_path_branches, executable),
        task(check_independent_runtime_declaration_conditions, executable),
        task(check_value_completeness, executable),
        task(check_array_branch_lengths, executable),
        task(check_sequence_comparison_context, executable),
        task(check_pack_use_points, executable),
        task(check_generic_compile_time_errors, executable),
        task(check_independent_type_errors, executable),
        task(check_independent_projections, executable),
        task(check_contextual_trial_paths, executable),
        task(check_enum_equality_cache, executable),
        task(check_comptime_use_points, executable),
        task(check_compiler_diagnostics, executable),
        task(check_target_values, executable),
        task(check_parametric_address_diagnostics, executable),
        task(check_nested_implementation_packs, executable),
        task(check_trait_field_instance_sites, executable),
        task(check_independent_definition_names, executable),
        task(check_query_failures_in_declaration_conditions, executable),
        task(check_callable_expansion_deduction, executable),
        isolated(check_generic_instances, executable),
        isolated(check_comptime_conditions, executable),
        isolated(check_cross_file_types, executable),
    ])
    checks.finish()
    print("Type checker and dump probes passed.")


if __name__ == "__main__":
    main()