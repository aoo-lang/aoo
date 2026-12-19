"""Check the program type table, function signatures and contextual expression types."""

import argparse
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import cast

from stage_schema import records
from test_deferred_checks import check_deferred_checks
from test_frontend import check, diagnostics, run
from test_grouped_calls import grouped_call_types
from test_modules import write

from type_checks.aliases import check_dependent_value_arguments, check_type_aliases
from type_checks.calls import check_lambda_comptime, check_defaults, check_callable_values
from type_checks.dump import (
    Target,
    Conversion,
    Pattern,
    Statement,
    Expression,
    Discriminant,
    TypeEntry,
    ArgumentPack,
    ExpansionStep,
    Expansion,
    Instance,
    Dump,
)
from type_checks.instances import (
    check_nominal_types,
    check_type_depth,
    check_instantiation_limits,
    check_generic_instances,
    check_comptime_conditions,
)
from type_checks.interop import check_c_keyword_types, check_c_arguments
from type_checks.literals import (
    check_builtin_primitives,
    check_comptime_value_spelling,
    check_string_slice_lengths,
    check_void_types,
    check_exact_values,
    check_numeric_corpus,
)
from type_checks.operators import (
    check_contextual_operators,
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
from type_checks.packs import check_parameter_packs, check_pack_calls
from type_checks.rules import (
    check_cases,
    check_audited_examples,
    check_lowering_inputs,
    check_containers,
    check_variant_context,
    check_binding_patterns,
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


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    executable = parser.parse_args(namespace=Options()).executable.resolve()
    check_deferred_checks(executable)
    grouped_call_types(executable)
    check_control_flow(executable)
    check_builtin_primitives(executable)
    check_comptime_value_spelling(executable)
    check_parameter_packs(executable)
    check_pack_calls(executable)
    check_cases(executable)
    check_type_depth(executable)
    check_instantiation_limits(executable)
    check_containers(executable)
    check_variant_context(executable)
    check_binding_patterns(executable)
    check_lambda_comptime(executable)
    check_callable_values(executable)
    check_type_aliases(executable)
    check_dependent_value_arguments(executable)
    check_defaults(executable)
    check_audited_examples(executable)
    check_lowering_inputs(executable)
    check_void_types(executable)
    check_redundant_casts(executable)
    check_string_slice_lengths(executable)
    check_exact_values(executable)
    check_operator_paths(executable)
    check_numeric_corpus(executable)
    check_c_arguments(executable)
    with TemporaryDirectory(dir=executable.parent) as temporary:
        root = Path(temporary)
        check_c_keyword_types(executable, root)
        check_nominal_types(executable, root)
        check_trait_operators(executable, root)
        check_traits(executable, root)
        check_trait_rules(executable, root)
        check_trait_path_calls(executable)
        check_contextual_operators(executable)
        check_operator_operand_diagnostics(executable)
        check_builtin_operator_lookup(executable)
        check_nested_operators(executable)
        check_nested_contextual_operators(executable)
        check_contextual_comparisons(executable)
        check_missing_operand_context(executable)
        check_nested_comparisons_and_lambdas(executable)
        check_trait_instances(executable, root)
        check_trait_specialization(executable)
        check_generic_instances(executable, root)
        check_comptime_conditions(executable, root)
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
    print("Type checker and dump probes passed.")


if __name__ == "__main__":
    main()