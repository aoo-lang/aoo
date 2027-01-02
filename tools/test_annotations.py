"""Compile the design examples and verify diagnostic families at annotated source lines."""

from __future__ import annotations

import argparse
import ast
import sys
from collections import defaultdict
from pathlib import Path

from check_runner import CheckRunner, add_jobs, isolated
from test_frontend import diagnostic_messages, diagnostics, run
from test_resolve import ROOT, module_fixtures, standard_fixtures

TESTS = ROOT / "tests"
WAITING: dict[str, set[int]] = {}
# These OK markers contradict the ownership rules. Verify the specific disagreement.
CONFLICTS: dict[str, dict[int, set[str]]] = {}
# Check diagnostics on their source tokens where a design marker describes
# the same error on a different line.
MISPLACED: dict[str, dict[int, tuple[int, str]]] = {
    "compile-time/folds.aoo": {26: (23, "type.binary-operator")},
    "compile-time/list_expansion.aoo": {93: (89, "type.unknown-member")},
    "compile-time/parameter_packs.aoo": {186: (182, "own.access-overlap")},
    "expressions/value_construction.aoo": {183: (179, "type.initializer-count")},
    "statements/if.aoo": {25: (23, "parse.expected-token")},
    "statements/loops.aoo": {386: (387, "own.merge-state")},
    "statements/return.aoo": {53: (49, "own.pointer-escape"), 56: (49, "own.pointer-escape")},
    "traits/trait_queries.aoo": {60: (52, "own.immutable")},
    "types/noreturn_type.aoo": {19: (17, "parse.noreturn-postfix")},
}
# A design line can depend on more than one round of the roadmap. Record the
# first round that can decide its annotated expectation.
DEFERRED: dict[str, dict[int, set[int]]] = {
    "compile-time/parameter_packs.aoo": {16: {220}},
    "types/type_expressions.aoo": {16: {13, 15, 17}},
    "types/type_selection.aoo": {16: {
        1, 4, 5, 6, 7, 8, 25, 26, 27, 28, 29, 32, 33, 34, 35, 36, 38, 39, 40, 41, 42, 43, 47, 51, 52, 55, 56, 59, 63,
        67, 72, 73, 77, 80, 84, 87, 88, 92, 93, 96, 97, 98, 99,
    }},
}
# Generator/iteration diagnostics are checked as exact sets to catch errors on nearby positive cases
# and extra errors after recovering from a malformed loop head. Holes are filtered below.
ROUND_13_DIAGNOSTICS: dict[str, dict[int, set[str]]] = {
    "functions/generator_functions.aoo": {
        34: {"type.generator-parameter"}, 43: {"type.generator-parameter"}, 51: {"type.generator-parameter"},
        59: {"type.generator-parameter"}, 68: {"type.generator-parameter"}, 78: {"type.return-path"},
        88: {"type.mismatch"}, 94: {"type.literal-type"}, 99: {"type.yield-context"}, 100: {"own.pointer-escape"},
        108: {"type.yield-context"}, 130: {"own.pointer-escape"}, 141: {"own.pointer-escape"}, 153: {"own.loop-overlap"},
        156: {"own.pointer-escape"}, 167: {"own.missing-void-marker"}, 199: {"own.pointer-escape"},
        209: {"type.literal-type"}, 213: {"type.yield-value"}, 225: {"type.mismatch"}, 270: {"type.generator-contract"},
    },
    "program/standard_library-2.aoo": {7: {"type.iterator-step-missing"}, 17: {"type.iterator-step-missing"}},
    "program/standard_library-3.aoo": {14: {"type.iterator-step-shape"}},
    "statements/loops.aoo": {
        125: {"type.iteration-result"}, 129: {"type.iteration-result"}, 134: {"type.iteration-result"},
        149: {"own.loop-grant"}, 151: {"type.iterable"}, 152: {"type.iteration-type"}, 175: {"type.mismatch"},
        188: {"type.prvalue-marker"}, 246: {"own.immutable"}, 248: {"type.iteration-type"}, 252: {"type.iteration-type"},
        255: {"own.pointer-escape"}, 260: {"type.iteration-type"}, 307: {"own.loop-grant"}, 309: {"type.iterable"},
        326: {"parse.loop-discard-mutability"}, 327: {"type.iteration-type"}, 350: {"parse.expected-token"},
        351: {"parse.for-head-parentheses"}, 354: {"parse.for-head-construction"}, 364: {"type.unwrap"},
        365: {"parse.for-condition-declaration"}, 366: {"parse.expected-token", "parse.unexpected-token"},
        371: {"parse.loop-binding-type"}, 394: {"own.merge-state"}, 401: {"own.use-void"},
    },
    "types/noreturn_type.aoo": {40: {"type.return-path"}, 44: {"type.mismatch"}, 93: {"type.mismatch"}},
}
# An unlisted Error in the checking core must be diagnosed by the type checker.
FAMILIES: dict[str, dict[str, set[int]]] = {
    "types/enum_body_order.aoo": {"parse.": {26, 31, 37, 42}, "own.": {49}},
    "compiler-identifiers/error_if.aoo": {"resolve.path-start": {10}},
    "compiler-identifiers/ignored_text.aoo": {"lex.reserved-character": {11}, "parse.compiler-modifier-brackets": {15}},
    "c-interop/c_types.aoo": {"resolve.c-type": {17, 20}, "parse.": {21}, "own.immutable": {66}},
    "c-interop/exporting_functions_to_c.aoo": {"parse.": {18, 19, 22}},
    "c-interop/importing_c_declarations.aoo": {"parse.": {10, 11, 12, 15, 23}, "resolve.": {13, 14, 20}},
    "compile-time/comptime_parameters.aoo": {
        "type.comptime-parameter": {218}, "parse.": {42}, "resolve.comptime-default-scope": {176, 177},
        "type.unknown-member": {264}, "resolve.type-member": {265, 266},
        "type.argument-count": {273, 274, 277, 283, 284, 295}, "type.argument-name": {275},
        "type.duplicate-argument": {276}, "own.immutable": {288}, "own.use-void": {290},
    },
    "compiler-identifiers/forms_and_positions.aoo": {
        "parse.postfix-adjacency": {4}, "parse.expected-token": {11, 46}, "parse.declarator-initializer": {12},
        "parse.compiler-declaration": {6, 49, 52, 53, 54, 55, 68, 69, 70, 71}, "type.compiler-item": {14}, "type.unknown-name": {45, 48},
    },
    "compiler-identifiers/names_and_modules.aoo": {"parse.compiler-declaration": {6}, "parse.": {7}, "type.compiler-item": {8}},
    "compile-time/conditional_declarations.aoo": {"type.unknown-name": {69}, "parse.": {57}, "type.declaration-condition": {13, 14, 21, 29, 31, 35, 36, 37, 47}},
    "compile-time/compile_time_if.aoo": {"type.unknown-member": {37, 58}, "type.array-reflection": {66}},
    "compile-time/parametric_constants.aoo": {"type.constant-arguments": {25}},
    "compiler-identifiers/build_option.aoo": {
        "type.mismatch": {17}, "type.condition": {18}, "type.build-option": {19},
    },
    "compile-time/expansion_statements.aoo": {
        "parse.pack-expansion-adjacency": {30}, "parse.expected-token": {31}, "type.pack-length": {42},
        "parse.pack-expansion-pattern": {47}, "resolve.pack-expansion": {48, 49},
        "parse.pack-expansion-statement": {56, 74}, "type.discarded-place": {60, 61},
        "own.use-void": {63}, "parse.pack-expansion-position": {75, 82},
    },
    "compile-time/folds.aoo": {
        "type.pack-fold": {13, 48, 127, 128}, "type.declaration-condition": {110, 112, 113},
        "parse.fold-operator": {52, 53, 54, 55, 56, 62, 63},
        "resolve.pack-expansion": {57, 89}, "parse.fold-adjacency": {58, 59}, "parse.pack-expansion-position": {60},
    },
    "compile-time/list_expansion.aoo": {
        "parse.pack-expansion-item": {13, 14, 15, 16}, "own.parameter-address": {17},
        "parse.fold-pattern": {18, 42, 120}, "parse.pack-expansion-pattern": {19, 63, 64},
        "resolve.pack-expansion": {20, 21, 60, 61, 62, 85}, "type.pack-length": {37, 71},
        "resolve.label-shadowing": {65}, "resolve.unknown-label": {66}, "type.pack-index": {84},
        "type.unknown-name": {97},
    },
    "compile-time/parameter_packs.aoo": {
        "parse.": {15, 16, 26, 27, 99}, "parse.fold-operator": {30}, "own.view-marker": {51},
        "parse.loop-binding-transfer": {103}, "resolve.pack-expansion": {168, 169, 170},
        "parse.pack-expansion-position": {171}, "parse.pack-expansion-pattern": {176, 177},
        "parse.pack-expansion-adjacency": {178}, "type.constraint": {215, 217},
    },
    "traits/forwarding_implementations.aoo": {
        "type.trait-pointer-default": {21, 110, 123}, "type.constraint": {37, 38, 52, 140},
        "type.trait-pointer-forwarding": {42, 59, 60, 63, 66, 69, 72, 75, 118, 133},
        "own.view-marker": {55}, "type.declaration-condition": {83},
    },
    "examples/parameters_and_pointers.aoo": {"own.pointer-escape": {19}, "own.access-overlap": {30, 34}, "own.immutable": {37}},
    "expressions/assignment.aoo": {"own.": {6, 12, 17, 27, 41, 43, 45}, "own.immutable": {73}},
    "expressions/conditions.aoo": {"parse.": {58, 62}, "parse.condition-context": {77}, "own.": {35}},
    "expressions/conversions.aoo": {"own.": {19, 21, 95}, "own.use-void": {152}},
    "expressions/enum_variant_construction.aoo": {"own.": {24, 28}},
    "expressions/indexing_and_slicing.aoo": {"parse.": {47, 146, 190}, "own.immutable": {34, 50}, "type.index": {37}},
    "expressions/operator_overloading.aoo": {
        "type.duplicate-member": {506, 507, 514, 520, 525},
        "parse.": {148, 152, 156, 160, 161, 191, 199, 207, 211, 212, 213}, "parse.operator-visibility": {218, 219, 233},
        "type.deduction-missing": {251}, "type.conversion-path": {259},
        "type.mismatch": {278}, "type.comparison": {299, 300}, "type.declaration-condition": {316},
        "type.ambiguous-operator": {330, 331, 332, 333, 350, 351}, "resolve.type-member": {342},
        "parse.comparison-receiver": {355, 356, 357},
    },
    "expressions/operator_precedence.aoo": {"parse.": {12, 13, 15, 45, 47}, "parse.postfix-adjacency": {44}},
    "expressions/places_and_prvalues.aoo": {"own.dynamic-element-move": {80}, "own.destructor-field": {82}},
    "expressions/ranges.aoo": {"parse.": {3, 4, 5, 13, 14}},
    "expressions/value_construction.aoo": {
        "parse.": {78, 152, 160}, "own.": {69, 72, 89}, "parse.spread-equals": {168},
        "resolve.pack-expansion": {171}, "type.positional-expansion": {172},
        "own.use-void": {212}, "type.initializer": {266},
    },
    "functions/default_values.aoo": {"parse.default-marker": {48}},
    "functions/formatted_string_arguments.aoo": {
        "parse.": {29, 31, 32}, "own.missing-void-marker": {26}, "resolve.type-member": {45}, "type.formatted-argument": {52},
        "parse.pack-expansion-position": {60},
    },
    "functions/function_declarations.aoo": {"resolve.": {4, 6, 7}},
    "functions/lambdas_and_captures.aoo": {
        "resolve.": {81, 83, 86, 95, 96},
        "own.": {17, 23, 25, 30, 31, 39, 47, 65, 71},
    },
    "functions/methods_and_receivers.aoo": {"parse.": {45, 46, 50, 51}, "own.": {16, 22, 24, 67, 68, 84}},
    "functions/named_arguments.aoo": {
        "parse.": {24}, "own.": {43, 55, 57},
        "type.positional-argument-order": {90}, "parse.pack-expansion-position": {91},
    },
    "functions/view_parameters.aoo": {"own.parameter-address": {28}},
    "functions/void_contracts.aoo": {
        "parse.": {46, 49}, "own.": {22, 26, 42, 66, 114}, "own.contract-owned": {85},
        "own.contract-overlap": {146, 147}, "own.use-void": {163},
    },
    "lexical/identifiers.aoo": {"lex.": {7, 11, 23}, "parse.": {1, 8, 10, 13, 14, 15, 18, 22}},
    "lexical/labels.aoo": {
        "lex.": {7}, "parse.": {11}, "parse.pack-expansion-adjacency": {30, 31},
        "parse.pack-selection-adjacency": {32}, "resolve.unknown-label": {33, 34},
        "resolve.label-shadowing": {36}, "resolve.pack-label-target": {37},
    },
    "lexical/numeric_literals.aoo": {"lex.": {2, 3, 27, 28, 29, 30, 38, 39, 40, 42, 43, 52, 53, 54, 57, 69, 70}, "parse.": {55, 56}},
    "lexical/operators_and_punctuation.aoo": {"lex.": {5, 6, 7}, "parse.": {4}},
    "lexical/string_and_character_literals.aoo": {"lex.literal-line-break": {124}, "lex.interpolation-line-break": {156}, "own.immutable": {70}, "lex.": {9, 10, 11, 12, 13, 99, 100, 101, 109, 113, 114, 115, 116, 117, 119, 152, 153, 154, 172, 173, 174}},
    "ownership/access_overlap.aoo": {"own.": {40, 46, 52, 55, 58, 66, 70, 73, 79}, "own.access-overlap": {90, 91, 103, 113, 119, 135}},
    "ownership/destruction.aoo": {
        "own.": {48, 56, 60}, "own.merge-state": {115}, "own.destructor-field": {119, 155, 156, 180, 181, 183},
        "own.destructor-self": {214, 220},
    },
    "ownership/dup.aoo": {"type.unknown-name": {185, 190}, "parse.": {53}, "own.": {20, 35, 41, 51, 52, 78, 81, 84, 109, 119, 125, 129, 140, 153, 161, 165, 170, 181}},
    "ownership/moving_and_voiding.aoo": {
        "parse.": {20}, "own.": {22, 30, 44, 45, 48, 49, 50, 72, 78, 88, 116, 123},
        "own.merge-state": {138, 139}, "own.use-void": {143},
    },
    "ownership/mutability.aoo": {"parse.": {25}, "own.": {12, 21, 22, 29, 35, 42, 45, 46, 49}},
    "ownership/pointer_safety.aoo": {
        "own.": {18, 20, 27, 34, 41, 52, 59}, "own.address-exposed": {80}, "own.immutable": {84}, "own.pointer-escape": {87, 96},
    },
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
    "program/global_variables.aoo": {"parse.": {42, 43, 44}, "own.": {48, 51, 52, 53}},
    "program/holes.aoo": {"parse.": {29, 30, 31, 32}},
    "program/imports.aoo": {"parse.": {7, 19, 39, 40, 41, 43}, "resolve.": {9, 11, 21, 23, 29, 32, 38}},
    "program/modules-1.aoo": {"parse.": {3, 5, 7}},
    "program/modules-2.aoo": {"parse.": {3}},
    "program/paths-1.aoo": {"resolve.": {22, 26}},
    "program/paths-5.aoo": {"resolve.": {8}},
    "program/re_exports-1.aoo": {"resolve.": {4}},
    "program/re_exports-2.aoo": {"resolve.": {4}},
    "program/scopes.aoo": {
        "resolve.": {8, 22, 24, 25, 26, 27, 28, 29, 30, 36, 43},
        "resolve.path-item": {66}, "type.name-category": {91}, "resolve.shadowing": {81, 94, 95, 98},
    },
    "program/top_level_if.aoo": {"parse.top-level-condition": {34, 38, 42, 46}, "parse.": {51, 54, 58}},
    "reflection/enum_items.aoo": {"resolve.type-member": {18}, "resolve.reflection-item": {12, 14}},
    "reflection/reflection_handles.aoo": {
        "resolve.member-path": {20, 39}, "type.field-path": {41, 42, 47}, "type.private-field": {58, 59, 63},
        "type.field-handle": {60}, "type.declaration-condition": {77}, "type.variant-pattern": {106, 171},
    },
    "reflection/type_items.aoo": {"resolve.reflection-item": {23}, "type.array-reflection": {27, 29}, "type.reflection-name": {53}},
    "reflection/reflection_items.aoo": {"resolve.reflection-item": {25}, "type.deduction-missing": {24}, "resolve.pack-dependency": {90, 91}, "type.pack-item": {97, 98}},
    "statements/break_and_continue.aoo": {"parse.": {36}, "resolve.": {19, 43, 52}},
    "statements/blocks.aoo": {"parse.": {27}},
    "statements/destructuring.aoo": {"parse.": {35, 59, 60}, "resolve.": {33}, "own.": {20, 27, 32, 44, 48, 53}},
    "statements/if.aoo": {"parse.": {11, 34, 55, 62, 129, 130, 131}, "parse.unwrap-declaration-head": {132}, "own.": {122}},
    "statements/loops.aoo": {
        "type.discarded-place": {422, 423},
        "parse.": {18, 30, 42, 46, 60, 64, 82, 194, 295, 326, 350, 351, 354, 365, 366, 371, 409},
        "own.": {69, 72, 80, 84, 150, 154, 160, 166, 183, 189, 203, 246, 255, 303, 401},
    },
    "statements/match.aoo": {"parse.": {114, 121, 329}, "parse.match-only-else": {381, 384}, "resolve.": {185, 189}, "own.": {125, 132, 136, 160, 213, 220, 225, 231, 254, 263, 276, 284}},
    "statements/return.aoo": {"own.": {26, 30}},
    "statements/unwrapping_in_expressions.aoo": {
        "parse.unwrap-operator": {48}, "parse.unbraced-unwrap": {89}, "parse.unwrap-head": {103}, "own.use-void": {110},
    },
    "statements/unwrapping_with_else.aoo": {"parse.": {147, 149, 152}, "parse.unbraced-unwrap": {193, 195, 198}, "parse.unwrap-initializer": {239}, "parse.match-only-else": {227, 253}, "type.unwrap-block-value": {251, 272, 276}, "type.variant-payload": {151}, "own.": {171}},
    "traits/field_requirements-1.aoo": {"parse.": {126}, "type.trait-field": {72, 88, 94, 100, 106, 122, 146, 156, 171}},
    "traits/trait_pointers.aoo": {"own.immutable": {24, 108}, "own.indirect-move": {112, 238, 239}, "type.trait-pointer-member": {122, 123, 124, 125, 126, 145, 147}},
    "traits/field_requirements-2.aoo": {"type.private-field": {12}},
    "traits/trait_implementations-2.aoo": {"type.trait-module": {6}},
    "traits/trait_aliases.aoo": {"parse.": {24}},
    "traits/trait_queries.aoo": {"type.trait-mutable-target": {9}, "type.constraint": {49}},
    "traits/trait_declarations.aoo": {
        "type.argument-count": {149}, "own.immutable": {152},
        "parse.": {39}, "type.unknown-member": {70, 148}, "type.trait-missing": {78}, "type.constraint": {119}, "type.trait-cast": {124},
    },
    "traits/trait_implementations-1.aoo": {"parse.": {185}, "type.trait-default": {205}, "type.argument-name": {220}},
    "types/arrays.aoo": {"parse.": {7}, "own.": {23}},
    "traits/method_resolution.aoo": {
        "own.": {332}, "resolve.type-member": {223}, "type.trait-missing": {325, 327}, "type.trait-dereference": {326},
        "type.trait-path": {344, 345, 346, 347}, "type.argument-type": {348}, "type.argument-count": {354}, "type.static-receiver": {357},
        "type.ambiguous-method": {51, 77, 78}, "type.ambiguous-operator": {149, 271}, "type.operator-operand": {197},
        "type.binary-operator": {384},
    },
    "types/callable_types.aoo": {"parse.": {85, 130, 243}, "own.": {20, 38, 49, 91, 138, 142, 144, 145, 152, 165}},
    "types/compound_types.aoo": {"type.duplicate-member": {168, 173, 178, 186}, "parse.": {125}, "resolve.": {17, 71}, "own.": {28, 29}},
    "types/enums.aoo": {"type.duplicate-member": {295, 302, 309}, "type.enum-failure": {314}, "own.untagged-payload": {253},
                        "type.enum-reflection": {277}, "parse.": {12, 121, 214, 287}, "resolve.": {149, 152, 165, 283}, "own.": {279}},
    "types/field_packs.aoo": {"own.immutable": {81}, "own.use-void": {91}, "own.contract-field": {126}},
    "types/iterator_types.aoo": {"parse.": {22}, "own.": {41, 42}},
    "types/noreturn_type.aoo": {"parse.": {21, 56}},
    "types/pointers.aoo": {"own.": {62}},
    "types/range_types.aoo": {"parse.": {6, 7, 25}},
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
        header = ROOT / "tools/fixtures/c-interop.h"
        extra = header.with_name(f"{file.stem}.h")
        return [file, header, *([extra] if extra.is_file() else [])]
    if file.parent.name == "program" and file.stem == "top_level_if":
        return [file, ROOT / "tools/fixtures/top_level_if.h"]
    return [file]


def line_codes(executable: Path, file: Path, fixtures: Path, failures: list[str] | None = None) -> dict[int, set[str]]:
    unused = failures is not None and file.name in {"unused_names-1.aoo", "unused_names-2.aoo"}
    # The stubs omit the String destructor and the Text implementation.
    shipped_std = unused or file.name == "string_and_character_literals.aoo"
    standard: list[str | Path] = [] if shipped_std else ["--no-std", *standard_fixtures(file)]
    result = run(executable, "--emit", "mir", *inputs_for(file), *standard, fixtures, unused=unused, shipped_std=shipped_std)
    if unused and failures is not None:
        expected = [line for line, source in enumerate(file.read_text(encoding="utf-8").splitlines(), 1)
                    if "// OK: The compiler emits a warning" in source]
        actual = sorted(int(match[2]) for match, _ in diagnostic_messages(result)
                        if Path(match[1]) == file and match[6] == "warning" and match[7].startswith("unused."))
        if actual != expected:
            failures.append(f"{file.name}: expected one unused-name warning each on {expected}, got {actual}")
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
    codes = line_codes(executable, file, fixtures, failures)
    if key == "compile-time/comptime_parameters.aoo":
        # Earlier invalid calls in the same function can hold back instantiation.
        lines = file.read_text(encoding="utf-8").splitlines()
        body = lines.index("void comptimeDefaults() {")
        call = next(i for i, line in enumerate(lines) if 'add1("asd", "asd");' in line)
        single_call = fixtures.parent / file.name
        single_call.write_text("\n".join([*lines[:body + 1], *([""] * (call - body - 1)), lines[call], "}"]), encoding="utf-8")
        codes[call + 1].update(line_codes(executable, single_call, fixtures).get(call + 1, ()))
    if key == "statements/unwrapping_with_else.aoo":
        for number in (68, 69):
            if codes[number]:
                failures.append(f"{key}:{number}: unexpected error in formatted construction: {sorted(codes[number])}")
    # The design uses String without importing it. Preserve the original line numbers
    # and separately compile those expectations with the missing import supplied.
    imported: dict[int, set[str]] = {}
    if key == "statements/destructuring.aoo":
        with_import = fixtures.parent / file.name
        with_import.write_text(file.read_text(encoding="utf-8") + "\nimport std:text:String;", encoding="utf-8")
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
    if key.startswith("reflection/") or key in {"c-interop/c_types.aoo", "types/enum_body_order.aoo"}:
        unmarked = {number: actual for number, actual in codes.items() if number not in annotations and actual}
        if unmarked:
            failures.append(f"{key}: unexpected unmarked diagnostics {unmarked}")
        if key == "reflection/reflection_items.aoo" and codes[74] != {"type.pack-item"}:
            failures.append(f"{key}:74: expected only type.pack-item, got {sorted(codes[74])}")
        if key == "c-interop/c_types.aoo":
            recovery = {"parse.expected-name", "parse.expected-token", "parse.unexpected-token"}
            if codes[21] != recovery:
                failures.append(f"{key}:21: expected {sorted(recovery)}, got {sorted(codes[21])}")
    if key in {"functions/lambdas_and_captures.aoo", "types/callable_types.aoo"} or key.startswith(("program/top_level_visibility-", "program/export_facade-")):
        unmarked = {number: actual for number, actual in codes.items() if number not in annotations and actual}
        expected: dict[int, set[str]] = {line: {"parse.hole"} for line in (117, 205, 206)} if key == "types/callable_types.aoo" else {}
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


def check_family_keys() -> None:
    path = Path(__file__)
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    families = next(
        node.value for node in tree.body
        if isinstance(node, ast.AnnAssign) and isinstance(node.target, ast.Name) and node.target.id == "FAMILIES"
    )
    assert families is not None
    for mapping in (node for node in ast.walk(families) if isinstance(node, ast.Dict)):
        seen: set[str] = set()
        for key in mapping.keys:
            if not isinstance(key, ast.Constant) or not isinstance(key.value, str):
                raise SystemExit(f"{path}:{mapping.lineno}: diagnostic family keys must be string literals")
            if key.value in seen:
                raise SystemExit(f"{path}:{key.lineno}: duplicate diagnostic family key {key.value!r}")
            seen.add(key.value)


if __name__ == "__main__":
    check_family_keys()
    main()