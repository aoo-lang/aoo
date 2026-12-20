"""Compile the design examples and verify diagnostic families at annotated source lines."""

from __future__ import annotations

import argparse
import sys
from collections import defaultdict
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated
from test_frontend import diagnostics, run
from test_resolve import ROOT, module_fixtures, standard_fixtures

TESTS = ROOT / "tests"
WAITING: dict[str, set[int]] = {}
# These OK markers contradict the ownership rules. Verify the specific disagreement.
CONFLICTS: dict[str, dict[int, set[str]]] = {
    "types/range_types.aoo": {16: {"own.parameter-address"}},
}
# The marker is on the closing brace. Check the diagnostic on the token that
# actually violates the rule until the designers move the marker there.
MISPLACED: dict[str, dict[int, tuple[int, str]]] = {
    "compile-time/folds.aoo": {26: (23, "type.binary-operator")},
    "compile-time/list_expansion.aoo": {89: (85, "type.unknown-member")},
    "compile-time/parameter_packs.aoo": {186: (182, "own.access-overlap")},
    "expressions/value_construction.aoo": {183: (179, "type.initializer-count")},
    "statements/if.aoo": {25: (23, "parse.expected-token")},
    "statements/return.aoo": {53: (49, "own.pointer-escape"), 56: (49, "own.pointer-escape")},
    "types/noreturn_type.aoo": {19: (17, "parse.noreturn-postfix")},
}
# A design line can depend on more than one round of the roadmap. Record the
# first round that can decide its annotated expectation.
DEFERRED: dict[str, dict[int, set[int]]] = {}
# Generator/iteration diagnostics are checked as exact sets to catch errors on nearby positive cases
# and extra errors after recovering from a malformed loop head. Holes are filtered below.
ROUND_13_DIAGNOSTICS: dict[str, dict[int, set[str]]] = {
    "functions/generator_functions.aoo": {
        34: {"type.generator-parameter"}, 43: {"type.generator-parameter"}, 51: {"type.generator-parameter"},
        59: {"type.generator-parameter"}, 68: {"type.generator-parameter"}, 78: {"type.return-path"},
        88: {"type.mismatch"}, 94: {"type.literal-type"}, 99: {"type.yield-context"}, 100: {"own.pointer-escape"},
        108: {"type.yield-context"}, 126: {"own.pointer-escape"}, 137: {"own.pointer-escape"}, 149: {"own.loop-overlap"},
        152: {"own.pointer-escape"}, 163: {"own.missing-void-marker"}, 195: {"own.pointer-escape"},
        205: {"type.literal-type"}, 209: {"type.yield-value"}, 221: {"type.mismatch"},
    },
    "program/standard_library-2.aoo": {7: {"type.iterator-step-missing"}},
    "program/standard_library-3.aoo": {14: {"type.iterator-step-shape"}},
    "statements/loops.aoo": {
        123: {"type.iteration-result"}, 127: {"type.iteration-result"}, 132: {"type.iteration-result"},
        147: {"own.loop-grant"}, 149: {"type.iterable"}, 150: {"type.iteration-type"}, 173: {"type.mismatch"},
        186: {"type.prvalue-marker"}, 244: {"own.immutable"}, 246: {"type.iteration-type"}, 250: {"type.iteration-type"},
        253: {"own.pointer-escape"}, 258: {"type.iteration-type"}, 305: {"own.loop-grant"}, 307: {"type.iterable"},
        324: {"parse.loop-discard-mutability"}, 325: {"type.iteration-type"}, 348: {"parse.expected-token"},
        349: {"parse.for-head-parentheses"}, 352: {"parse.for-head-construction"}, 362: {"type.unwrap"},
        363: {"parse.for-condition-declaration"}, 364: {"parse.expected-token", "parse.unexpected-token"},
        369: {"parse.loop-binding-type"},
    },
    "types/noreturn_type.aoo": {40: {"type.return-path"}},
}
# An unlisted Error in the checking core must be diagnosed by the type checker.
FAMILIES: dict[str, dict[str, set[int]]] = {
    "c-interop/c_types.aoo": {"resolve.c-type": {15}, "parse.": {17}, "own.immutable": {62}},
    "c-interop/exporting_functions_to_c.aoo": {"parse.": {17, 18, 21}},
    "c-interop/importing_c_declarations.aoo": {"parse.": {10, 11, 12, 15, 23}, "resolve.": {13, 14, 20}},
    "compile-time/comptime_parameters.aoo": {"parse.": {42}, "type.constraint": {151}},
    "compile-time/conditional_declarations.aoo": {"parse.": {57}, "type.declaration-condition": {13, 14, 21, 29, 31, 35, 36, 37, 47}},
    "compile-time/compile_time_if.aoo": {"type.unknown-member": {37, 58}, "type.array-reflection": {66}},
    "compile-time/parametric_constants.aoo": {"type.constant-arguments": {25}},
    "compile-time/folds.aoo": {
        "type.pack-fold": {13, 48},
        "parse.fold-operator": {52, 53, 54, 55, 56, 62, 63},
        "resolve.pack-expansion": {57}, "parse.fold-adjacency": {58, 59}, "parse.pack-expansion-position": {60},
    },
    "compile-time/list_expansion.aoo": {
        "parse.pack-expansion-item": {13, 14, 15, 16}, "own.parameter-address": {17},
        "parse.fold-pattern": {18, 38, 116}, "parse.pack-expansion-pattern": {19, 59, 60},
        "resolve.pack-expansion": {20, 21, 56, 57, 58, 81}, "type.pack-length": {33, 67},
        "resolve.label-shadowing": {61}, "resolve.unknown-label": {62}, "type.pack-index": {80},
        "type.unknown-name": {93},
    },
    "compile-time/parameter_packs.aoo": {
        "parse.": {15, 16, 26, 27, 99}, "parse.fold-operator": {30}, "own.view-marker": {51},
        "parse.loop-binding-transfer": {103}, "resolve.pack-expansion": {168, 169, 170},
        "parse.pack-expansion-position": {171}, "parse.pack-expansion-pattern": {176, 177},
        "parse.pack-expansion-adjacency": {178},
    },
    "examples/parameters_and_pointers.aoo": {"own.pointer-escape": {19}, "own.access-overlap": {30, 34}, "own.immutable": {37}},
    "expressions/assignment.aoo": {"own.": {6, 12, 17, 27, 41, 43, 45}},
    "expressions/conditions.aoo": {"parse.": {55, 59}, "parse.condition-context": {74}, "own.": {32}},
    "expressions/conversions.aoo": {"own.": {19, 21, 95}},
    "expressions/enum_variant_construction.aoo": {"own.": {24, 28}},
    "expressions/indexing_and_slicing.aoo": {"parse.": {47, 102}, "own.immutable": {34, 50}, "type.index": {37}},
    "expressions/operator_overloading.aoo": {
        "parse.": {148, 152, 156, 160, 161, 191, 199, 207, 211, 212, 213}, "parse.operator-visibility": {218, 219, 233},
        "type.deduction-missing": {251}, "type.conversion-path": {259},
        "type.mismatch": {278}, "type.comparison": {299, 300}, "type.declaration-condition": {316},
        "type.ambiguous-operator": {330, 331, 332, 333, 350, 351}, "resolve.type-member": {342},
        "parse.comparison-receiver": {355, 356, 357},
    },
    "expressions/operator_precedence.aoo": {"parse.": {12, 13, 15, 45, 47}},
    "expressions/ranges.aoo": {"parse.": {3, 4, 5, 13, 14}},
    "expressions/value_construction.aoo": {
        "parse.": {78, 152, 160}, "own.": {69, 72, 89}, "parse.spread-equals": {168},
        "parse.spread-spacing": {169}, "resolve.pack-expansion": {171}, "type.positional-expansion": {172},
    },
    "functions/default_values.aoo": {"parse.": {33}},
    "functions/formatted_string_arguments.aoo": {
        "parse.": {29, 31, 32}, "own.missing-void-marker": {26}, "resolve.type-member": {45}, "type.formatted-argument": {52},
        "parse.pack-expansion-position": {60},
    },
    "functions/function_declarations.aoo": {"resolve.": {4, 6, 7}},
    "functions/lambdas_and_captures.aoo": {
        "resolve.": {81, 83, 86, 95, 96},
        "own.": {17, 23, 25, 30, 31, 39, 47, 65, 71},
    },
    "functions/methods_and_receivers.aoo": {"parse.": {45, 46}, "own.": {16, 22, 24}},
    "functions/named_arguments.aoo": {
        "parse.": {24}, "own.": {43, 55, 57},
        "type.positional-argument-order": {90}, "parse.pack-expansion-position": {91},
    },
    "functions/void_contracts.aoo": {"parse.": {46, 49}, "own.": {22, 26, 42, 66, 114}, "own.contract-owned": {85}},
    "lexical/identifiers.aoo": {"lex.": {7, 11, 23}, "parse.": {1, 8, 10, 13, 14, 15, 18, 22}},
    "lexical/labels.aoo": {
        "lex.": {7}, "parse.": {11}, "parse.pack-expansion-adjacency": {30, 31},
        "parse.pack-selection-adjacency": {32}, "resolve.unknown-label": {33, 34},
        "resolve.label-shadowing": {36}, "resolve.pack-label-target": {37},
    },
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
    "program/top_level_visibility-1.aoo": {
        "resolve.block-export": {21}, "resolve.duplicate-name": {41},
        "parse.": {38, 48, 49, 50, 51, 52}, "resolve.path-item": {57},
    },
    "program/top_level_visibility-2.aoo": {
        "resolve.missing-export": {4}, "resolve.path-item": {37}, "resolve.shadowing": {40},
    },
    "program/top_level_visibility-3.aoo": {
        "resolve.duplicate-name": {6}, "parse.current-module-import": {17},
    },
    "program/top_level_visibility-4.aoo": {
        "resolve.missing-export": {5, 6}, "resolve.path-item": {18, 19},
    },
    "program/top_level_visibility-6.aoo": {"type.interface-visibility": {23, 24, 25, 27, 28, 29, 33, 34, 35, 39, 40, 47, 51, 60}},
    "program/entry_point-2.aoo": {"resolve.": {1}},
    "program/entry_point-3.aoo": {"resolve.": {1}},
    "program/export_facade-shapes.aoo": {"resolve.block-export": {12}},
    "program/export_facade-app.aoo": {"resolve.": {5, 6}, "type.interface-visibility": {7, 8}},
    "program/export_facade-client.aoo": {"resolve.": {4, 5}},
    "program/exports.aoo": {"parse.": {10, 26, 37}, "resolve.": {32}},
    "program/global_variables.aoo": {"parse.": {24, 25, 26}, "own.": {30, 33, 34, 35}},
    "program/holes.aoo": {"parse.": {29, 30, 31, 32}},
    "program/imports.aoo": {"parse.": {7, 17, 19, 39, 40, 41}, "resolve.": {9, 11, 21, 23, 29, 32, 38}},
    "program/modules-1.aoo": {"parse.": {3, 5, 7}},
    "program/modules-2.aoo": {"parse.": {3}},
    "program/paths-1.aoo": {"resolve.": {22, 26}},
    "program/paths-5.aoo": {"resolve.": {8}},
    "program/re_exports-1.aoo": {"resolve.": {4}},
    "program/re_exports-2.aoo": {"resolve.": {4}},
    "program/scopes.aoo": {"resolve.": {8, 22, 24, 25, 26, 27, 28, 29, 30, 36, 43}},
    "reflection/enum_items.aoo": {"resolve.type-member": {18}, "resolve.reflection-item": {12, 14}},
    "reflection/reflection_handles.aoo": {
        "resolve.member-path": {20, 39}, "type.field-path": {41, 42, 47}, "type.private-field": {58, 59, 63},
        "type.field-handle": {60}, "type.declaration-condition": {77}, "type.variant-pattern": {106, 171},
    },
    "reflection/type_items.aoo": {"resolve.reflection-item": {23}, "type.array-reflection": {27, 29}, "type.reflection-name": {53}},
    "reflection/reflection_items.aoo": {"resolve.reflection-item": {25}, "type.deduction-missing": {24}, "resolve.pack-dependency": {52, 53}, "type.pack-item": {59, 60}},
    "statements/break_and_continue.aoo": {"parse.": {36}, "resolve.": {19, 43}},
    "statements/destructuring.aoo": {"parse.": {35, 59, 60}, "resolve.": {33}, "own.": {20, 27, 32, 44, 48, 53}},
    "statements/if.aoo": {"parse.": {11, 34, 49, 116, 117, 118, 119}, "own.": {109}},
    "statements/loops.aoo": {
        "parse.": {16, 28, 40, 44, 58, 62, 80, 192, 293, 324, 348, 349, 352, 363, 364, 369},
        "own.": {67, 70, 78, 82, 148, 152, 158, 164, 181, 187, 201, 244, 253, 301},
    },
    "statements/match.aoo": {"parse.": {114, 121, 321}, "parse.match-only-else": {373, 376}, "resolve.": {177, 181}, "own.": {125, 132, 136, 152, 205, 212, 217, 223, 246, 255, 268, 276}},
    "statements/return.aoo": {"own.": {26, 30}},
    "statements/unwrapping_with_else.aoo": {"parse.": {121, 125, 127, 130}, "parse.unwrap-initializer": {157}, "parse.match-only-else": {145, 171}, "type.unwrap-block-value": {169, 190, 194}, "own.": {117}},
    "traits/field_requirements-1.aoo": {"parse.": {126}, "type.trait-field": {72, 88, 94, 100, 106, 122, 146, 156, 171}},
    "traits/trait_pointers.aoo": {"own.immutable": {24, 108}, "own.indirect-move": {112}, "type.trait-pointer-member": {122, 123, 124, 125, 126, 148, 149}},
    "traits/field_requirements-2.aoo": {"type.private-field": {12}},
    "traits/trait_implementations-2.aoo": {"type.trait-module": {6}},
    "traits/trait_aliases.aoo": {"parse.": {24}},
    "traits/trait_queries.aoo": {"type.trait-mutable-target": {9}, "type.constraint": {49}},
    "traits/trait_declarations.aoo": {
        "parse.": {39}, "type.unknown-member": {70}, "type.trait-missing": {78}, "type.constraint": {119}, "type.trait-cast": {124},
    },
    "traits/trait_implementations-1.aoo": {"parse.": {156, 185}, "type.trait-default": {205}, "type.argument-name": {220}},
    "types/arrays.aoo": {"parse.": {7}, "own.": {23}},
    "traits/method_resolution.aoo": {
        "own.": {332}, "resolve.type-member": {223}, "type.trait-missing": {325, 327}, "type.trait-dereference": {326},
        "type.trait-path": {344, 345, 346, 347}, "type.argument-type": {348}, "type.argument-count": {354}, "type.static-receiver": {357},
        "type.ambiguous-method": {51, 77, 78}, "type.ambiguous-operator": {149, 271}, "type.operator-operand": {197},
        "type.binary-operator": {384},
    },
    "types/callable_types.aoo": {"parse.": {85, 130}, "own.": {20, 38, 49, 91, 138, 142, 144, 145, 152, 165}},
    "types/compound_types.aoo": {"parse.": {125}, "resolve.": {17, 71}, "own.": {28, 29}},
    "types/enums.aoo": {"type.enum-reflection": {262}, "parse.": {12, 121, 211, 272}, "resolve.": {149, 152, 165, 268}, "own.": {250, 264}},
    "types/field_packs.aoo": {"own.immutable": {81}, "own.use-void": {91}, "own.contract-field": {126}},
    "types/iterator_types.aoo": {"parse.": {22}, "own.": {41, 42}},
    "types/noreturn_type.aoo": {"parse.": {21, 54}},
    "types/pointers.aoo": {"own.": {62}},
    "types/range_types.aoo": {"parse.": {6, 7, 24}},
    "types/slices.aoo": {"own.": {32}},
    "types/type_expressions.aoo": {"parse.": {6}},
}


class Options(argparse.Namespace):
    executable: Path
    jobs: int


def inputs_for(file: Path) -> list[Path]:
    group = file.stem.partition("-")[0]
    if group in {"paths", "re_exports", "export_facade", "field_requirements", "trait_implementations", "top_level_visibility"}:
        return [file, *(p for p in sorted(file.parent.glob(f"{group}-*.aoo")) if p != file)]
    if file.parent.name == "c-interop" and file.stem != "exporting_functions_to_c":
        return [file, ROOT / "tools/fixtures/c-interop.h"]
    return [file]


def line_codes(executable: Path, file: Path, fixtures: Path) -> dict[int, set[str]]:
    result = run(executable, "--emit", "mir", *inputs_for(file), "--no-std", *standard_fixtures(file), fixtures)
    codes: dict[int, set[str]] = defaultdict(set)
    for path, first, _, last, _, code in diagnostics(result):
        if Path(path) == file:
            codes[first].add(code)
            if code in {"lex.literal-line-break", "lex.interpolation-line-break"}:
                codes[last].add(code)
    return codes


def check_annotations(executable: Path, root: Path, file: Path) -> tuple[list[str], tuple[int, ...]]:
    fixtures = module_fixtures(root)
    # The cross-module trait examples import these declarations without defining their modules.
    (fixtures / "vault.aoo").write_text("module vault; export type Vault { private u64 secret; }", encoding="utf-8")
    (fixtures / "geometry.aoo").write_text("module geometry; export type Point {}", encoding="utf-8")
    (fixtures / "io.aoo").write_text("module io; export trait Show {}", encoding="utf-8")
    failures: list[str] = []
    checked = deferred = waiting = misplaced = conflicts = supplemented = typed_calls = 0
    key = file.relative_to(TESTS).as_posix()
    codes = line_codes(executable, file, fixtures)
    if key == "statements/unwrapping_with_else.aoo":
        for number in (63, 64):
            if codes[number]:
                failures.append(f"{key}:{number}: unexpected error in formatted construction: {sorted(codes[number])}")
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
    # Instantiate the isolated address pattern even though the surrounding
    # declaration intentionally contains several independent parser errors.
    if key == "compile-time/list_expansion.aoo":
        lines = file.read_text(encoding="utf-8").splitlines()
        address = fixtures.parent / "expanded_parameter_address.aoo"
        address.write_text("\n".join([lines[0], *[""] * 4, lines[5], *[""] * 10, lines[16], "}",
                                       "void exercise() { patterns(1); }"]), encoding="utf-8")
        codes[17].update(line_codes(executable, address, fixtures).get(17, set()))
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
        if expected_round_13 := ROUND_13_DIAGNOSTICS.get(key, {}).get(number):
            if "// Error" not in line_text or actual != expected_round_13:
                failures.append(f"{key}:{number}: expected {sorted(expected_round_13)}, got {sorted(actual)}")
        elif "// Error" in line_text:
            families = tuple(prefix for prefix, lines in FAMILIES.get(key, {}).items() if number in lines) or ("type.",)
            if not any(code.startswith(families) for code in actual):
                failures.append(f"{key}:{number}: expected {' or '.join(families)}, got {sorted(actual)}")
        elif actual:
            failures.append(f"{key}:{number}: unexpected {sorted(actual)}")
    if key in ROUND_13_DIAGNOSTICS or key in {"program/standard_library-1.aoo", "types/iterator_types.aoo"}:
        locations = annotations | {primary for primary, _ in MISPLACED.get(key, {}).values()}
        collateral = {number: actual - {"parse.hole"} for number, actual in codes.items()
                      if number not in locations and actual - {"parse.hole"}}
        if collateral:
            failures.append(f"{key}: unexpected unmarked diagnostics {collateral}")
    if key.startswith("reflection/") or key == "c-interop/c_types.aoo":
        unmarked = {number: actual for number, actual in codes.items() if number not in annotations and actual}
        if unmarked:
            failures.append(f"{key}: unexpected unmarked diagnostics {unmarked}")
        if key == "reflection/reflection_items.aoo" and codes[36] != {"type.pack-item"}:
            failures.append(f"{key}:36: expected only type.pack-item, got {sorted(codes[36])}")
        if key == "c-interop/c_types.aoo":
            recovery = {"parse.expected-name", "parse.expected-token", "parse.unexpected-token"}
            if codes[17] != recovery:
                failures.append(f"{key}:17: expected {sorted(recovery)}, got {sorted(codes[17])}")
    if key in {"functions/lambdas_and_captures.aoo", "types/callable_types.aoo"} or key.startswith(("program/top_level_visibility-", "program/export_facade-")):
        unmarked = {number: actual for number, actual in codes.items() if number not in annotations and actual}
        expected: dict[int, set[str]] = {117: {"parse.hole"}} if key == "types/callable_types.aoo" else {}
        if unmarked != expected:
            failures.append(f"{key}: expected unmarked diagnostics {expected}, got {unmarked}")
    for lines in [*DEFERRED.get(key, {}).values(), *FAMILIES.get(key, {}).values(), WAITING.get(key, set()),
                  set(CONFLICTS.get(key, {})), set(MISPLACED.get(key, {})), set(ROUND_13_DIAGNOSTICS.get(key, {}))]:
        if extra := lines - annotations:
            failures.append(f"{key}: stale annotation entries {sorted(extra)}")
    return failures, (checked, deferred, waiting, misplaced, conflicts, supplemented, typed_calls)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    options = parser.parse_args(namespace=Options())
    executable = options.executable.resolve()

    files = sorted(TESTS.rglob("*.aoo"))
    checks = CheckRunner(options.jobs)
    cases = (isolated(check_annotations, executable, file, label=file.relative_to(TESTS).as_posix())
             for file in files)
    results = checks.run(cases)
    counts = zip(*(counts for _, counts in results)) if results else [(0,)] * 7
    checked, deferred, waiting, misplaced, conflicts, supplemented, typed_calls = map(sum, counts)
    print(f"{checked} checked, {misplaced} checked at their source token, {supplemented} checked with the missing import, "
          f"{typed_calls} checked with a typed argument, {deferred} deferred, {waiting} waiting on design, {conflicts} conflicting OK markers")
    failures = [failure for messages, _ in results for failure in messages]
    if failures:
        sys.stdout.flush()
        for failure in failures:
            print(failure, file=sys.stderr)
    checks.finish()
    if failures:
        raise SystemExit(1)


if __name__ == "__main__":
    main()