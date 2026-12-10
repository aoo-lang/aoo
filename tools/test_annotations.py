"""Compile the design examples and verify diagnostic families at annotated source lines."""

from __future__ import annotations

import argparse
from collections import defaultdict
from pathlib import Path
from tempfile import TemporaryDirectory

from test_frontend import diagnostics, run
from test_resolve import ROOT, STD, module_fixtures

TESTS = ROOT / "tests"
WAITING: dict[str, set[int]] = {
    "compile-time/comptime_parameters.aoo": {139},  # Local same shadows a function.
    "functions/generator_functions.aoo": {158},  # Holder.numbers is private.
    "functions/void_contracts.aoo": {59},  # Parameter label shadows the global.
    "lexical/numeric_literals.aoo": {91},  # A prior declaration already binds mixed.
    "statements/destructuring.aoo": {67},  # String is not imported.
}
# The marker is on the closing brace. Check the diagnostic on the token that
# actually violates the rule until the designers move the marker there.
MISPLACED: dict[str, dict[int, tuple[int, str]]] = {
    "statements/if.aoo": {25: (23, "parse.expected-token")},
    "types/noreturn_type.aoo": {19: (17, "parse.noreturn-postfix")},
}
# A design line can depend on more than one phase. Record the first phase
# that can decide its annotated expectation.
DEFERRED: dict[str, dict[int, set[int]]] = {
    "c-interop/c_compatible_closure_types.aoo": {5: {14, 16, 24}},
    "c-interop/c_types.aoo": {5: {15, 33, 36, 49, 50, 51, 62}},
    "c-interop/calling_c_functions.aoo": {5: {19, 21, 23, 29, 35, 48, 55, 65, 66, 67, 69}},
    "c-interop/exporting_functions_to_c.aoo": {5: {12, 13, 14, 15, 16}},
    "c-interop/importing_c_declarations.aoo": {5: {13, 14}},
    "compile-time/compile_time_if.aoo": {6: {37, 58, 66}},
    "compile-time/compile_time_known_expressions.aoo": {6: {16, 29, 30, 37, 39, 40, 50}},
    "compile-time/comptime_parameters.aoo": {6: {114, 117, 119, 122, 129, 130, 144}, 7: {11, 23, 50}, 8: {88}},
    "compile-time/conditional_declarations.aoo": {6: {13, 14, 21, 29, 31, 35, 36, 37, 47}},
    "compile-time/parameter_packs.aoo": {8: {23, 37, 47, 56, 57, 58, 67, 69, 73, 75, 79, 80, 81, 89, 100, 110, 113, 126, 134, 135, 149, 156}},
    "compile-time/parametric_constants.aoo": {6: {10, 11, 12, 25, 32, 36}},
    "expressions/assignment.aoo": {4: {17}},
    "expressions/conditions.aoo": {4: {32}},
    "expressions/conversions.aoo": {4: {19, 21}},
    "expressions/enum_variant_construction.aoo": {4: {24, 28}, 6: {43}},
    "expressions/indexing_and_slicing.aoo": {7: {34, 37, 50, 78, 79, 83, 87, 91, 98, 106}},
    "expressions/operator_overloading.aoo": {7: {139, 183, 187, 195, 203}},
    "expressions/operator_precedence.aoo": {7: {28}},
    "expressions/value_construction.aoo": {4: {72}},
    "functions/formatted_string_arguments.aoo": {8: {22, 24, 26, 27, 28, 45}},
    "functions/generator_functions.aoo": {8: {32, 41, 49, 57, 66, 76, 86, 92, 97, 98, 106, 124, 135, 147, 150, 161, 193, 203, 207}},
    "functions/lambdas_and_captures.aoo": {8: {17, 19, 21, 23, 25, 30, 31, 39, 47, 65, 71}},
    "functions/methods_and_receivers.aoo": {4: {16, 22, 24}},
    "functions/named_arguments.aoo": {4: {55}},
    "functions/void_contracts.aoo": {4: {22, 26, 42, 66, 101}, 6: {13}},
    "ownership/access_overlap.aoo": {4: {40, 46, 52, 55, 58, 66, 70, 73, 79}},
    "ownership/destruction.aoo": {4: {48, 52, 56, 60}},
    "ownership/dup.aoo": {4: {35, 41, 51, 52, 78, 81, 84, 119, 125, 129, 140, 153, 161, 165, 170, 181}},
    "ownership/moving_and_voiding.aoo": {4: {30, 72, 78, 88, 116, 123}},
    "ownership/mutability.aoo": {4: {12, 21, 22, 29, 35, 42, 45, 46, 49}},
    "ownership/pointer_safety.aoo": {4: {18, 20, 27, 34, 41, 52, 59}},
    "ownership/transfers.aoo": {4: {25, 33, 43, 56, 60, 61}},
    "program/global_variables.aoo": {4: {30, 33, 34, 35}, 6: {20, 21, 22, 48, 49, 50}},
    "program/standard_library-2.aoo": {8: {7}},
    "program/standard_library-3.aoo": {8: {14}},
    "reflection/enum_items.aoo": {9: {12, 14, 18, 19}},
    "reflection/reflection_handles.aoo": {9: {25, 41, 42, 47, 58, 59, 60, 63, 77, 124, 125}},
    "reflection/reflection_items.aoo": {9: {22, 23, 24, 25, 26, 36, 37}},
    "reflection/type_items.aoo": {9: {23, 27, 29, 41, 59, 84, 109, 110, 111, 123, 129, 130, 137}},
    "statements/destructuring.aoo": {4: {20, 27, 32, 44, 48, 53}},
    "statements/loops.aoo": {4: {67, 70, 78, 82, 148, 152, 158, 164, 181, 187, 201}, 8: {123, 127, 132, 147, 149, 150, 173, 186, 214}},
    "statements/match.aoo": {4: {125, 132, 136, 152, 205, 217, 223, 246, 255, 268, 276}, 5: {274}},
    "statements/return.aoo": {4: {26, 30, 53, 56}},
    "statements/unwrapping_with_else.aoo": {4: {117}, 6: {49, 87, 93}},
    "traits/field_requirements-1.aoo": {7: {44, 64, 72, 88, 94, 100, 106, 122, 146, 156}},
    "traits/field_requirements-2.aoo": {7: {12}},
    "traits/method_resolution.aoo": {7: {51, 77, 78, 94, 149}},
    "traits/trait_aliases.aoo": {7: {14}},
    "traits/trait_declarations.aoo": {7: {32, 38}},
    "traits/trait_implementations-1.aoo": {7: {112, 118, 127, 135, 145, 161, 165, 182}},
    "traits/trait_implementations-2.aoo": {7: {6}},
    "traits/trait_pointers.aoo": {7: {24, 35, 39, 41, 45, 71, 77, 83, 89, 108, 112}},
    "traits/unions_and_intersections.aoo": {7: {7}},
    "types/arrays.aoo": {4: {23}},
    "types/callable_types.aoo": {4: {20, 38, 49, 91, 138, 142, 144, 145, 152, 165}, 7: {69}, 8: {25, 41, 42, 47, 61, 129, 179, 180, 197}},
    "types/compound_types.aoo": {4: {28, 29}, 6: {145, 146}},
    "types/enums.aoo": {4: {250, 264}, 6: {196, 197}, 9: {262}},
    "types/iterator_types.aoo": {4: {41, 42}},
    "types/noreturn_type.aoo": {8: {40}},
    "types/pointers.aoo": {4: {62}, 7: {81, 82}},
    "types/slices.aoo": {4: {32}},
    "types/visibility.aoo": {7: {40, 41}},
}
# An unlisted Error in the checking core must be diagnosed by the type checker.
FAMILIES: dict[str, dict[str, set[int]]] = {
    "c-interop/c_types.aoo": {"parse.": {17}},
    "c-interop/exporting_functions_to_c.aoo": {"parse.": {17, 18, 21}},
    "c-interop/importing_c_declarations.aoo": {"parse.": {10, 11, 12, 15, 23}, "resolve.": {20}},
    "compile-time/comptime_parameters.aoo": {"parse.": {42}},
    "compile-time/conditional_declarations.aoo": {"parse.": {57}},
    "compile-time/parameter_packs.aoo": {"parse.": {15, 16, 26, 27, 99}},
    "expressions/assignment.aoo": {"own.": {6, 12, 27}},
    "expressions/conversions.aoo": {"own.": {95}},
    "expressions/conditions.aoo": {"parse.": {55, 59, 74}},
    "expressions/indexing_and_slicing.aoo": {"parse.": {47, 102}},
    "expressions/operator_overloading.aoo": {"parse.": {148, 152, 156, 160, 161, 191, 199, 207, 211, 212, 213}},
    "expressions/operator_precedence.aoo": {"parse.": {12, 13, 15, 45, 47}},
    "expressions/ranges.aoo": {"parse.": {3, 4, 5, 13, 14}},
    "expressions/value_construction.aoo": {"parse.": {78, 152, 160}, "own.": {69, 89}},
    "functions/default_values.aoo": {"parse.": {33}},
    "functions/formatted_string_arguments.aoo": {"parse.": {29, 31, 32}},
    "functions/function_declarations.aoo": {"resolve.": {4, 6, 7}},
    "functions/lambdas_and_captures.aoo": {"resolve.": {81, 83, 86}},
    "functions/methods_and_receivers.aoo": {"parse.": {45, 46}},
    "functions/named_arguments.aoo": {"parse.": {24}, "own.": {43, 57}},
    "functions/void_contracts.aoo": {"parse.": {46, 49}},
    "lexical/identifiers.aoo": {"lex.": {7, 11, 23}, "parse.": {1, 8, 10, 13, 14, 15, 18, 22}},
    "lexical/labels.aoo": {"lex.": {7}, "parse.": {11}},
    "lexical/numeric_literals.aoo": {"lex.": {2, 3, 27, 28, 29, 30, 38, 39, 40, 42, 43, 52, 53, 54, 57, 69, 70}, "parse.": {55, 56}},
    "lexical/operators_and_punctuation.aoo": {"lex.": {5, 6, 7}, "parse.": {4}},
    "lexical/string_and_character_literals.aoo": {"lex.literal-line-break": {76}, "lex.interpolation-line-break": {108}, "lex.": {8, 9, 10, 11, 12, 53, 54, 55, 61, 65, 66, 67, 68, 69, 71, 104, 105, 106, 124, 125, 126}},
    "ownership/dup.aoo": {"parse.": {53}, "own.": {20, 109}},
    "ownership/transfers.aoo": {"own.": {24}},
    "ownership/moving_and_voiding.aoo": {"parse.": {20}, "own.": {22, 44, 45, 48, 49, 50}},
    "ownership/mutability.aoo": {"parse.": {25}},
    "program/entry_point-2.aoo": {"resolve.": {1}},
    "program/entry_point-3.aoo": {"resolve.": {1}},
    "program/exports.aoo": {"parse.": {8, 9, 11, 27, 38}, "resolve.": {10, 33}},
    "program/global_variables.aoo": {"parse.": {24, 25, 26}},
    "program/holes.aoo": {"parse.": {29, 30, 31, 32}},
    "program/imports.aoo": {"parse.": {7, 17, 19, 21, 23, 39, 40, 41}, "resolve.": {9, 11, 29, 32, 38}},
    "program/modules-1.aoo": {"parse.": {3, 5, 7}},
    "program/modules-2.aoo": {"parse.": {3}},
    "program/paths-1.aoo": {"resolve.": {22, 26}},
    "program/paths-5.aoo": {"resolve.": {8}},
    "program/re_exports-1.aoo": {"resolve.": {4}},
    "program/re_exports-2.aoo": {"resolve.": {4}},
    "program/scopes.aoo": {"resolve.": {8, 22, 24, 25, 26, 27, 28, 29, 30, 36, 43}},
    "reflection/reflection_handles.aoo": {"resolve.": {20, 39}},
    "statements/break_and_continue.aoo": {"parse.": {36}, "resolve.": {19, 43}},
    "statements/destructuring.aoo": {"parse.": {35, 59, 60}, "resolve.": {33}},
    "statements/if.aoo": {"parse.": {11, 34, 49, 116, 117, 118, 119}, "own.": {109}},
    "statements/loops.aoo": {"parse.": {12, 16, 28, 40, 44, 58, 62, 80, 192}},
    "statements/match.aoo": {"parse.": {114, 121, 321}, "resolve.": {177, 181}, "own.": {212}},
    "statements/unwrapping_with_else.aoo": {"parse.": {121, 125, 127, 130, 157}},
    "traits/field_requirements-1.aoo": {"parse.": {126}},
    "traits/trait_aliases.aoo": {"parse.": {24}},
    "traits/trait_declarations.aoo": {"parse.": {39}},
    "traits/trait_implementations-1.aoo": {"parse.": {156, 185}},
    "types/arrays.aoo": {"parse.": {7}},
    "types/callable_types.aoo": {"parse.": {85, 130}},
    "types/compound_types.aoo": {"parse.": {125}, "resolve.": {17, 71}},
    "types/enums.aoo": {"parse.": {12, 121, 211}, "resolve.": {149, 152, 165, 268}},
    "types/iterator_types.aoo": {"parse.": {22}},
    "types/noreturn_type.aoo": {"parse.": {21, 54}},
    "types/range_types.aoo": {"parse.": {6, 7, 24}},
    "types/type_expressions.aoo": {"parse.": {6}},
}


class Options(argparse.Namespace):
    executable: Path


def inputs_for(file: Path) -> list[Path]:
    group = file.stem.partition("-")[0]
    if group in {"paths", "re_exports", "field_requirements", "trait_implementations"}:
        return [file, *(p for p in sorted(file.parent.glob(f"{group}-*.aoo")) if p != file)]
    return [file]


def check_annotations(executable: Path, fixtures: Path) -> list[str]:
    failures: list[str] = []
    checked = deferred = waiting = misplaced = 0
    for file in sorted(TESTS.rglob("*.aoo")):
        key = file.relative_to(TESTS).as_posix()
        result = run(executable, *inputs_for(file), "-l", STD, "-l", fixtures)
        codes: dict[int, set[str]] = defaultdict(set)
        for path, first, _, last, _, code in diagnostics(result):
            if Path(path) == file:
                codes[first].add(code)
                if code in {"lex.literal-line-break", "lex.interpolation-line-break"}:
                    codes[last].add(code)
        annotations: set[int] = set()
        for number, line_text in enumerate(file.read_text(encoding="utf-8").splitlines(), 1):
            if "// Error" not in line_text and "// OK" not in line_text:
                continue
            annotations.add(number)
            if location := MISPLACED.get(key, {}).get(number):
                primary, code = location
                if code not in codes[primary] or "// Error" not in line_text:
                    failures.append(f"{key}:{number}: expected {code} on line {primary}")
                misplaced += 1
                continue
            if number in WAITING.get(key, set()):
                waiting += 1
                continue
            if any(number in lines for lines in DEFERRED.get(key, {}).values()):
                deferred += 1
                continue
            checked += 1
            actual = codes[number] - {"parse.hole"}
            if "// Error" in line_text:
                families = tuple(prefix for prefix, lines in FAMILIES.get(key, {}).items() if number in lines) or ("type.",)
                if not any(code.startswith(families) for code in actual):
                    failures.append(f"{key}:{number}: expected {' or '.join(families)}, got {sorted(actual)}")
            elif actual:
                failures.append(f"{key}:{number}: unexpected {sorted(actual)}")
        for lines in [*DEFERRED.get(key, {}).values(), *FAMILIES.get(key, {}).values()]:
            if extra := lines - annotations:
                failures.append(f"{key}: stale annotation entries {sorted(extra)}")
    print(f"{checked} checked, {misplaced} checked at their source token, {deferred} deferred, {waiting} waiting on design")
    return failures


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    options = parser.parse_args(namespace=Options())
    with TemporaryDirectory() as temporary:
        failures = check_annotations(options.executable.resolve(), module_fixtures(Path(temporary)))
    if failures:
        raise SystemExit("\n".join(failures))


if __name__ == "__main__":
    main()