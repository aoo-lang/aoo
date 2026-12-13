"""Compile the design examples and verify diagnostic families at annotated source lines."""

from __future__ import annotations

import argparse
from collections import defaultdict
from pathlib import Path
from tempfile import TemporaryDirectory

from test_frontend import diagnostics, run
from test_resolve import ROOT, STD, module_fixtures

TESTS = ROOT / "tests"
WAITING: dict[str, set[int]] = {}
# These OK markers contradict the ownership rules. Verify the specific disagreement.
CONFLICTS: dict[str, dict[int, set[str]]] = {
    "reflection/reflection_handles.aoo": {61: {"own.parameter-address"}, 76: {"own.immutable", "own.view-marker"}},
    "statements/loops.aoo": {205: {"own.immutable"}},
    "types/range_types.aoo": {16: {"own.parameter-address"}},
}
# The marker is on the closing brace. Check the diagnostic on the token that
# actually violates the rule until the designers move the marker there.
MISPLACED: dict[str, dict[int, tuple[int, str]]] = {
    "statements/if.aoo": {25: (23, "parse.expected-token")},
    "statements/return.aoo": {53: (49, "own.pointer-escape"), 56: (49, "own.pointer-escape")},
    "types/noreturn_type.aoo": {19: (17, "parse.noreturn-postfix")},
}
# A design line can depend on more than one round of the roadmap. Record the
# first round that can decide its annotated expectation.
DEFERRED: dict[str, dict[int, set[int]]] = {
    "compile-time/comptime_parameters.aoo": {12: {88}},
    "compile-time/conditional_declarations.aoo": {12: {29}},
    "compile-time/parameter_packs.aoo": {12: {23, 37, 47, 56, 57, 58, 67, 69, 73, 75, 79, 80, 81, 89, 100, 110, 113, 126, 134, 135, 149, 156}},
    "functions/formatted_string_arguments.aoo": {12: {22, 24, 26, 27, 28, 45}},
    "functions/generator_functions.aoo": {13: {32, 41, 49, 57, 66, 76, 86, 92, 97, 98, 106, 124, 135, 147, 150, 161, 193, 203, 207}},
    "functions/lambdas_and_captures.aoo": {11: {17, 19, 21, 23, 25, 30, 31, 39, 47, 65, 71}},
    "program/standard_library-2.aoo": {13: {7}},
    "program/standard_library-3.aoo": {13: {14}},
    "reflection/enum_items.aoo": {16: {12, 14, 18}},
    "reflection/reflection_handles.aoo": {16: {25, 41, 42, 47, 58, 59, 60, 63, 77, 124, 125}},
    "reflection/reflection_items.aoo": {16: {22, 23, 24, 25, 26, 36, 37}},
    "reflection/type_items.aoo": {16: {23, 27, 29, 41, 59, 84, 109, 110, 111, 123, 129, 130, 137}},
    "statements/loops.aoo": {13: {123, 127, 132, 147, 149, 150, 173, 186, 214}},
    "types/callable_types.aoo": {11: {25, 41, 42, 47, 61, 129, 179, 180, 197}},
    "types/enums.aoo": {16: {262}},
    "types/noreturn_type.aoo": {13: {40}},
}
# An unlisted Error in the checking core must be diagnosed by the type checker.
FAMILIES: dict[str, dict[str, set[int]]] = {
    "c-interop/c_types.aoo": {"resolve.c-type": {15}, "parse.": {17}, "own.immutable": {62}},
    "c-interop/exporting_functions_to_c.aoo": {"parse.": {17, 18, 21}},
    "c-interop/importing_c_declarations.aoo": {"parse.": {10, 11, 12, 15, 23}, "resolve.": {13, 14, 20}},
    "compile-time/comptime_parameters.aoo": {"parse.": {42}},
    "compile-time/conditional_declarations.aoo": {"parse.": {57}, "type.declaration-condition": {13, 14, 21, 31, 35, 36, 37, 47}},
    "compile-time/compile_time_if.aoo": {"type.unknown-member": {37, 58}, "type.array-reflection": {66}},
    "compile-time/parametric_constants.aoo": {"type.constant-arguments": {25}},
    "compile-time/parameter_packs.aoo": {"parse.": {15, 16, 26, 27, 99}},
    "expressions/assignment.aoo": {"own.": {6, 12, 17, 27}},
    "expressions/conditions.aoo": {"parse.": {55, 59}, "parse.condition-context": {74}, "own.": {32}},
    "expressions/conversions.aoo": {"own.": {19, 21, 95}},
    "expressions/enum_variant_construction.aoo": {"own.": {24, 28}},
    "expressions/indexing_and_slicing.aoo": {"parse.": {47, 102}, "own.immutable": {34, 50}, "type.index": {37}},
    "expressions/operator_overloading.aoo": {
        "parse.": {148, 152, 156, 160, 161, 191, 199, 207, 211, 212, 213}, "parse.operator-visibility": {218, 219, 233},
        "type.deduction-missing": {251}, "type.conversion-path": {259},
    },
    "expressions/operator_precedence.aoo": {"parse.": {12, 13, 15, 45, 47}},
    "expressions/ranges.aoo": {"parse.": {3, 4, 5, 13, 14}},
    "expressions/value_construction.aoo": {"parse.": {78, 152, 160}, "own.": {69, 72, 89}},
    "functions/default_values.aoo": {"parse.": {33}},
    "functions/formatted_string_arguments.aoo": {"parse.": {29, 31, 32}},
    "functions/function_declarations.aoo": {"resolve.": {4, 6, 7}},
    "functions/lambdas_and_captures.aoo": {"resolve.": {81, 83, 86, 95, 96}},
    "functions/methods_and_receivers.aoo": {"parse.": {45, 46}, "own.": {16, 22, 24}},
    "functions/named_arguments.aoo": {"parse.": {24}, "own.": {43, 55, 57}},
    "functions/void_contracts.aoo": {"parse.": {46, 49}, "own.": {22, 26, 42, 66, 101}},
    "lexical/identifiers.aoo": {"lex.": {7, 11, 23}, "parse.": {1, 8, 10, 13, 14, 15, 18, 22}},
    "lexical/labels.aoo": {"lex.": {7}, "parse.": {11}},
    "lexical/numeric_literals.aoo": {"lex.": {2, 3, 27, 28, 29, 30, 38, 39, 40, 42, 43, 52, 53, 54, 57, 69, 70}, "parse.": {55, 56}},
    "lexical/operators_and_punctuation.aoo": {"lex.": {5, 6, 7}, "parse.": {4}},
    "lexical/string_and_character_literals.aoo": {"lex.literal-line-break": {76}, "lex.interpolation-line-break": {108}, "lex.": {8, 9, 10, 11, 12, 53, 54, 55, 61, 65, 66, 67, 68, 69, 71, 104, 105, 106, 124, 125, 126}},
    "ownership/access_overlap.aoo": {"own.": {40, 46, 52, 55, 58, 66, 70, 73, 79}},
    "ownership/destruction.aoo": {"own.": {48, 56, 60}},
    "ownership/dup.aoo": {"parse.": {53}, "own.": {20, 35, 41, 51, 52, 78, 81, 84, 109, 119, 125, 129, 140, 153, 161, 165, 170, 181}},
    "ownership/moving_and_voiding.aoo": {"parse.": {20}, "own.": {22, 30, 44, 45, 48, 49, 50, 72, 78, 88, 116, 123}},
    "ownership/mutability.aoo": {"parse.": {25}, "own.": {12, 21, 22, 29, 35, 42, 45, 46, 49}},
    "ownership/pointer_safety.aoo": {"own.": {18, 20, 27, 34, 41, 52, 59}},
    "ownership/transfers.aoo": {"own.": {24, 25, 33, 43, 56, 60, 61}},
    "program/entry_point-2.aoo": {"resolve.": {1}},
    "program/entry_point-3.aoo": {"resolve.": {1}},
    "program/exports.aoo": {"parse.": {8, 9, 11, 27, 38}, "resolve.": {10, 33}},
    "program/global_variables.aoo": {"parse.": {24, 25, 26}, "own.": {30, 33, 34, 35}},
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
    "statements/destructuring.aoo": {"parse.": {35, 59, 60}, "resolve.": {33}, "own.": {20, 27, 32, 44, 48, 53}},
    "statements/if.aoo": {"parse.": {11, 34, 49, 116, 117, 118, 119}, "own.": {109}},
    "statements/loops.aoo": {"parse.": {12, 16, 28, 40, 44, 58, 62, 80, 192}, "own.": {67, 70, 78, 82, 148, 152, 158, 164, 181, 187, 201}},
    "statements/match.aoo": {"parse.": {114, 121, 321}, "parse.match-only-else": {373, 376}, "resolve.": {177, 181}, "own.": {125, 132, 136, 152, 205, 212, 217, 223, 246, 255, 268, 276}},
    "statements/return.aoo": {"own.": {26, 30}},
    "statements/unwrapping_with_else.aoo": {"parse.": {121, 125, 127, 130}, "parse.unwrap-initializer": {157}, "parse.match-only-else": {145, 171}, "type.unwrap-block-value": {169, 190, 194}, "own.": {117}},
    "traits/field_requirements-1.aoo": {"parse.": {126}, "type.trait-field": {72, 88, 94, 100, 106, 122, 146, 156, 171}},
    "traits/trait_pointers.aoo": {"own.immutable": {24, 108}, "own.indirect-move": {112}, "type.trait-pointer": {71, 77, 83, 89, 119}},
    "traits/field_requirements-2.aoo": {"type.private-field": {12}},
    "traits/trait_implementations-2.aoo": {"type.trait-module": {6}},
    "traits/trait_aliases.aoo": {"parse.": {24}},
    "traits/trait_declarations.aoo": {
        "parse.": {39}, "type.unknown-member": {70}, "type.trait-missing": {78}, "type.constraint": {119}, "type.trait-cast": {124},
    },
    "traits/trait_implementations-1.aoo": {"parse.": {156, 185}, "type.trait-default": {205}, "type.argument-name": {220}},
    "types/arrays.aoo": {"parse.": {7}, "own.": {23}},
    "traits/method_resolution.aoo": {"resolve.type-member": {223}, "type.trait-path": {222}, "type.ambiguous-method": {51, 77, 78}, "type.ambiguous-operator": {149}, "type.operator-operand": {197}},
    "types/callable_types.aoo": {"parse.": {85, 130}, "own.": {20, 38, 49, 91, 138, 142, 144, 145, 152, 165}},
    "types/compound_types.aoo": {"parse.": {125}, "resolve.": {17, 71}, "own.": {28, 29}},
    "types/enums.aoo": {"parse.": {12, 121, 211, 272}, "resolve.": {149, 152, 165, 268}, "own.": {250, 264}},
    "types/iterator_types.aoo": {"parse.": {22}, "own.": {41, 42}},
    "types/noreturn_type.aoo": {"parse.": {21, 54}},
    "types/pointers.aoo": {"own.": {62}},
    "types/range_types.aoo": {"parse.": {6, 7, 24}},
    "types/slices.aoo": {"own.": {32}},
    "types/type_expressions.aoo": {"parse.": {6}},
}


class Options(argparse.Namespace):
    executable: Path


def inputs_for(file: Path) -> list[Path]:
    group = file.stem.partition("-")[0]
    if group in {"paths", "re_exports", "field_requirements", "trait_implementations"}:
        return [file, *(p for p in sorted(file.parent.glob(f"{group}-*.aoo")) if p != file)]
    if file.parent.name == "c-interop" and file.stem != "exporting_functions_to_c":
        return [file, ROOT / "tools/fixtures/c-interop.h"]
    return [file]


def line_codes(executable: Path, file: Path, fixtures: Path) -> dict[int, set[str]]:
    result = run(executable, "--emit", "mir", *inputs_for(file), "--no-std", STD, fixtures)
    codes: dict[int, set[str]] = defaultdict(set)
    for path, first, _, last, _, code in diagnostics(result):
        if Path(path) == file:
            codes[first].add(code)
            if code in {"lex.literal-line-break", "lex.interpolation-line-break"}:
                codes[last].add(code)
    return codes


def check_annotations(executable: Path, fixtures: Path) -> list[str]:
    failures: list[str] = []
    checked = deferred = waiting = misplaced = conflicts = supplemented = typed_calls = 0
    for file in sorted(TESTS.rglob("*.aoo")):
        key = file.relative_to(TESTS).as_posix()
        codes = line_codes(executable, file, fixtures)
        # The design uses String without importing it. Preserve the original line numbers
        # and separately compile those expectations with the missing import supplied.
        imported: dict[int, set[str]] = {}
        if key == "statements/destructuring.aoo":
            with_import = fixtures.parent / file.name
            with_import.write_text(file.read_text(encoding="utf-8") + "\nimport std:container:String;", encoding="utf-8")
            imported = line_codes(executable, with_import, fixtures)
        typed_call: dict[int, set[str]] = {}
        if key == "compile-time/compile_time_if.aoo":
            # The example expects T=u8, but its unsuffixed 5 cannot deduce T.
            if "type.deduction-missing" not in codes[45]:
                failures.append(f"{key}:45: expected the unsuffixed argument to require a type")
            with_type = fixtures.parent / file.name
            with_type.write_text(file.read_text(encoding="utf-8").replace("mixed(5, true)", "mixed(5u8, true)"), encoding="utf-8")
            typed_call = line_codes(executable, with_type, fixtures)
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
            if conflict := CONFLICTS.get(key, {}).get(number):
                if codes[number] != conflict or "// OK" not in line_text:
                    failures.append(f"{key}:{number}: expected design disagreement {sorted(conflict)}, got {sorted(codes[number])}")
                conflicts += 1
                continue
            if number in WAITING.get(key, set()):
                waiting += 1
                continue
            if any(number in lines for lines in DEFERRED.get(key, {}).values()):
                deferred += 1
                continue
            if key == "statements/destructuring.aoo" and number in {20, 27, 32, 48, 53, 67}:
                actual = imported.get(number, set())
                supplemented += 1
            elif key == "compile-time/compile_time_if.aoo" and number == 37:
                actual = typed_call.get(number, set())
                typed_calls += 1
            else:
                actual = codes[number] - {"parse.hole"}
                checked += 1
            if "// Error" in line_text:
                families = tuple(prefix for prefix, lines in FAMILIES.get(key, {}).items() if number in lines) or ("type.",)
                if not any(code.startswith(families) for code in actual):
                    failures.append(f"{key}:{number}: expected {' or '.join(families)}, got {sorted(actual)}")
            elif actual:
                failures.append(f"{key}:{number}: unexpected {sorted(actual)}")
        for lines in [*DEFERRED.get(key, {}).values(), *FAMILIES.get(key, {}).values(), WAITING.get(key, set()),
                      set(CONFLICTS.get(key, {})), set(MISPLACED.get(key, {}))]:
            if extra := lines - annotations:
                failures.append(f"{key}: stale annotation entries {sorted(extra)}")
    print(f"{checked} checked, {misplaced} checked at their source token, {supplemented} checked with the missing import, "
          f"{typed_calls} checked with a typed argument, {deferred} deferred, {waiting} waiting on design, {conflicts} conflicting OK markers")
    return failures


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    options = parser.parse_args(namespace=Options())
    with TemporaryDirectory() as temporary:
        fixtures = module_fixtures(Path(temporary))
        # The cross-module trait examples import these declarations without defining their modules.
        (fixtures / "vault.aoo").write_text("module vault; export type Vault { private u64 secret; }", encoding="utf-8")
        (fixtures / "geometry.aoo").write_text("module geometry; export type Point {}", encoding="utf-8")
        (fixtures / "io.aoo").write_text("module io; export trait Show {}", encoding="utf-8")
        failures = check_annotations(options.executable.resolve(), fixtures)
    if failures:
        raise SystemExit("\n".join(failures))


if __name__ == "__main__":
    main()