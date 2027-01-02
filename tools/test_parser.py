"""Check the concrete syntax tree and parser stages through the aoo CLI."""

from __future__ import annotations

import argparse
from random import Random
from collections import defaultdict
from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
import tempfile
from typing import TYPE_CHECKING

from check_runner import CheckRunner, add_jobs, task
from stage_schema import is_array, is_object, records
from test_frontend import (
    DEFERRED,
    FIXTURES,
    ROOT,
    Token,
    check,
    diagnostic_messages,
    diagnostics,
    parse_token,
    run,
    source_markers,
)

if TYPE_CHECKING:
    from typing import TypeAlias


Span: TypeAlias = "tuple[int, int]"


@dataclass
class Leaf:
    token: int
    span: Span
    leading: Span
    trailing: Span


@dataclass
class Node:
    kind: str
    children: tuple[int, ...] = ()
    leaf: Leaf | None = None
    missing: int | None = None


@dataclass
class Tree:
    root: int
    nodes: list[Node]


class Options(argparse.Namespace):
    executable: Path
    jobs: int
    probes_only: bool
    details: bool


def object_fields(value: object) -> Mapping[str, object]:
    if not is_object(value):
        raise ValueError("expected an object in CST JSON")
    return value


def int_field(value: object) -> int:
    if not isinstance(value, int) or isinstance(value, bool):
        raise ValueError("expected an integer in CST JSON")
    return value


def string_field(value: object) -> str:
    if not isinstance(value, str):
        raise ValueError("expected a string in CST JSON")
    return value


def array_field(value: object) -> list[object]:
    if not is_array(value):
        raise ValueError("expected an array in CST JSON")
    return value


def read_trees(dump: bytes) -> dict[str, Tree]:
    trees: dict[str, Tree] = {}
    for fields in records("cst", dump):
        path = string_field(fields.get("file"))
        check(path not in trees, f"{path}: duplicate CST")
        nodes: list[Node] = []
        for value in array_field(fields.get("nodes")):
            entry = object_fields(value)
            kind = string_field(entry.get("kind"))
            if kind == "Token":
                numbers = [
                    int_field(entry.get(key))
                    for key in ("token", "begin", "end", "leadingBegin", "leadingEnd", "trailingBegin", "trailingEnd")
                ]
                token, begin, end, leading_begin, leading_end, trailing_begin, trailing_end = numbers
                check("children" not in entry, f"{path}: token leaf has children")
                nodes.append(Node(kind, leaf=Leaf(token, (begin, end), (leading_begin, leading_end),
                                                  (trailing_begin, trailing_end))))
            else:
                children = tuple(int_field(child) for child in array_field(entry.get("children")))
                check("token" not in entry, f"{path}: internal node refers to a token index")
                missing = None
                if kind == "Missing":
                    missing = int_field(entry.get("begin"))
                    check(not children and missing == int_field(entry.get("end")),
                          f"{path}: Missing node is not zero-width")
                nodes.append(Node(kind, children, missing=missing))
        trees[path] = Tree(int_field(fields.get("root")), nodes)
    return trees


def read_tokens(dump: bytes) -> dict[str, list[Token]]:
    tokens: defaultdict[str, list[Token]] = defaultdict(list)
    for row in records("token", dump):
        token = parse_token(row)
        tokens[token["file"]].append(token)
    return dict(tokens)


def inspect_tree(path: str, source: bytes, tree: Tree, tokens: list[Token]) -> list[Leaf]:
    check(bool(tree.nodes) and tree.root == len(tree.nodes) - 1, f"{path}: invalid arena root")
    check(tree.nodes[tree.root].kind == "File", f"{path}: root is not File")
    pending = [tree.root]
    visited: set[int] = set()
    leaves: list[Leaf] = []
    while pending:
        index = pending.pop()
        check(index not in visited, f"{path}: arena node {index} belongs to multiple parents")
        visited.add(index)
        node = tree.nodes[index]
        check(all(0 <= child < index for child in node.children), f"{path}: node {index} is not postorder")
        pending.extend(reversed(node.children))
        if node.leaf is not None:
            leaves.append(node.leaf)
        if node.missing is not None:
            check(0 <= node.missing <= len(source), f"{path}: Missing location is outside source")
    check(len(visited) == len(tree.nodes), f"{path}: arena contains orphaned nodes")
    check(bool(tokens) and tokens[-1]["kind"] == "End", f"{path}: lexer output has no EOF")
    check(bool(leaves) and leaves[-1].token == len(tokens) - 1, f"{path}: CST has no EOF leaf")

    cursor = 0
    reconstructed = bytearray()
    next_token = 0
    active = False
    for leaf in leaves:
        check(leaf.token == next_token and next_token < len(tokens), f"{path}: skipped or reordered lexer token")
        original = tokens[next_token]
        begin, end = leaf.span
        leading_begin, leading_end = leaf.leading
        trailing_begin, trailing_end = leaf.trailing
        first = not active
        last = end == original["end"]
        check(cursor == leading_begin <= leading_end == begin <= end == trailing_begin <= trailing_end <= len(source),
              f"{path}: leaf is not contiguous at byte {cursor}: {leaf}")
        check(original["begin"] <= begin <= end <= original["end"], f"{path}: leaf outside lexer token")
        if first:
            check(begin == original["begin"] and leaf.leading == (original["leadingBegin"], original["leadingEnd"]),
                  f"{path}: first piece lost original leading trivia")
        else:
            check(leading_begin == leading_end, f"{path}: split token duplicated leading trivia")
        if last:
            check(leaf.trailing == (original["trailingBegin"], original["trailingEnd"]),
                  f"{path}: last piece lost original trailing trivia")
            next_token += 1
            active = False
        else:
            check(begin < end and trailing_begin == trailing_end, f"{path}: invalid intermediate piece")
            active = True
        reconstructed.extend(source[leading_begin:trailing_end])
        cursor = trailing_end

    check(not active and next_token == len(tokens), f"{path}: unconsumed lexer tokens")
    check(bytes(reconstructed) == source, f"{path}: CST does not reconstruct the raw input")
    return leaves


def descendants(tree: Tree, start: int) -> set[str]:
    kinds: set[str] = set()
    pending = [start]
    while pending:
        node = tree.nodes[pending.pop()]
        kinds.add(node.kind)
        pending.extend(node.children)
    return kinds


def child_of_kind(tree: Tree, parent: int, kind: str) -> int:
    for child in tree.nodes[parent].children:
        if tree.nodes[child].kind == kind:
            return child
    raise ValueError(f"{tree.nodes[parent].kind} has no direct {kind} child")


def literal(executable: Path, source: str) -> tuple[Tree, list[str], list[Leaf]]:
    lexed = run(executable, "--emit", "token", "--literal-code", source)
    diagnostics(lexed)
    parsed = run(executable, "--emit", "cst", "--literal-code", source)
    codes = [diagnostic[-1] for diagnostic in diagnostics(parsed)]
    path = "<literal-code>"
    tree = read_trees(parsed.stdout)[path]
    leaves = inspect_tree(path, source.encode(), tree, read_tokens(lexed.stdout)[path])
    return tree, codes, leaves


def check_precedence(executable: Path) -> None:
    source = "i32 main() { return 1 + 2 * 3; }"
    tree, codes, _ = literal(executable, source)
    check(not codes, f"the basic function reported {codes}")
    function = child_of_kind(tree, tree.root, "FunctionDecl")
    block = child_of_kind(tree, function, "Block")
    returned = child_of_kind(tree, block, "ReturnStmt")
    additive = child_of_kind(tree, returned, "BinaryExpression")
    multiplicative = child_of_kind(tree, additive, "BinaryExpression")
    for parent, operator in ((additive, b"+"), (multiplicative, b"*")):
        leaf = tree.nodes[child_of_kind(tree, parent, "Token")].leaf
        if leaf is None:
            raise ValueError("operator is not a token")
        check(source.encode()[slice(*leaf.span)] == operator, f"incorrect grouping for {operator!r}")


def check_unwrap_expressions(executable: Path) -> None:
    positions = (
        "u8 global = VALUE;",
        "u8 f() => VALUE;",
        "u8 f() { return VALUE; }",
        "void f() { target = VALUE; }",
        "void f() { auto [x, y] = VALUE; }",
        "void f() { show(VALUE, 1); }",
        "void f() { show(slot := VALUE; 1); }",
        "void f() { show<N := VALUE>(); }",
        "void f() { show(f\"{VALUE}\"); }",
        "u8 f() => table[VALUE];",
        "u8 f() => 1 + (VALUE);",
        "Record f() => {value = VALUE};",
        "Record f() => {.(field) = VALUE};",
        "Record f() => {...=VALUE};",
        "u8[2] f() => [VALUE, 1];",
        "u8[2] f() => [VALUE; 2];",
        "void f() { auto n = [u8 saved = VALUE] u8() => saved; }",
        "void f() { auto n = [] u8() => VALUE; }",
        "void f() { u8 x = match y { 0 => VALUE; else => 0; }; }",
        "void f(u8... items) { ...(VALUE); }",
        "void f(u8... items) { show(...(VALUE)); }",
        "u8 f(u8... items) => ...+(VALUE);",
        "void f() { if (VALUE) {} }",
        "void f() { if ready(VALUE) {} }",
        "void f() { match (VALUE) { 0 => 1; else {} }; }",
        "void f() { for (VALUE) {} }",
        "void f() { for (u8! i = VALUE; ready(i); i++) {} }",
        "void f() { for (; VALUE; ) {} }",
        "void f() { for (; ready(); VALUE) {} }",
    )
    for position in positions:
        source = position.replace("VALUE", "lookup() else 0")
        tree, codes, _ = literal(executable, source)
        check(not codes and sum(node.kind == "UnwrapExpression" for node in tree.nodes) == 1, (source, codes))

    for bracket in ("show(VALUE, 1);", "show(VALUE);", "array[VALUE];", "Record {field = VALUE};", "VALUE;"):
        for handler in ("return", "return auto", "return 3", "break", "break 'loop", "continue", "{ break 3; }", "match { Missing => 3; }"):
            source = "void f() { 'loop: for { " + bracket.replace("VALUE", "lookup() else " + handler) + " } }"
            _, codes, _ = literal(executable, source)
            check(not codes, (source, codes))

    for value, operand, handler in (
        ("lookup() else lookup() else 0", "CallExpression", "UnwrapExpression"),
        ("if (c) lookup() else lookup() else 0", "IfExpression", "LiteralExpression"),
        ("lookup() + 1 else 0", "BinaryExpression", "LiteralExpression"),
    ):
        tree, codes, _ = literal(executable, "u8 f() => " + value + ";")
        check(not codes, (value, codes))
        outer = max(i for i, node in enumerate(tree.nodes) if node.kind == "UnwrapExpression")
        child_of_kind(tree, outer, operand)
        child_of_kind(tree, child_of_kind(tree, outer, "UnwrapHandler"), handler)

    def else_owners(source: str, expected: tuple[tuple[str, str], ...]) -> None:
        tree, codes, _ = literal(executable, source)
        check(not codes, (source, codes))
        starts: list[int | None] = []
        owners = []
        for node in tree.nodes:
            start = node.leaf.span[0] if node.leaf else node.missing
            starts.append(starts[node.children[0]] if node.children else start)
            for child in node.children:
                leaf = tree.nodes[child].leaf
                if leaf and source[slice(*leaf.span)] == "else":
                    owners.append((leaf.span[0], node.kind, starts[-1]))
        actual = [(kind, start) for _, kind, start in sorted(owners)]
        check(actual == [(kind, source.index(start)) for kind, start in expected], (source, actual, expected))

    first = ("IfExpression", "if (c)")
    second = ("IfExpression", "if (d)")
    unwrap = ("UnwrapExpression", "lookup(1)")
    conditional = "if (c) [] u8 () => 1 else [] u8 () => 2"
    for value, owners in (
        (conditional, (first,)),
        ("if (c) [] u8 () => 1 else if (d) [] u8 () => 2 else [] u8 () => 3", (first, second)),
        ("if (c) [] u8 (bool d) => if (d) 1 else 2 else [] u8 (bool d) => 3", (second, first)),
        ("if (c) [] F () => [] u8 () => 1 else [] F () => [] u8 () => 2", (first,)),
        ("if (c) [] u8 () => (lookup(1) else 0) else [] u8 () => 2", (unwrap, first)),
        ("if (c) [u8 b = lookup(1) else 0] u8 () => b else [u8 b = 1] u8 () => b", (unwrap, first)),
        ("if (c) a else [] u8 () => lookup(1) else 0", (first, ("UnwrapExpression", "if (c)"))),
        ("[] u8 (u8 x) => lookup(x) else 0", (("UnwrapExpression", "lookup(x)"),)),
        ("if (c) ([] u8 () => lookup(1) else 0) else other", (unwrap, first)),
        ("if (c) make([] u8 () => lookup(1) else 0) else other", (unwrap, first)),
        ("if (c) Holder { callback = [] u8 () => lookup(1) else 0 } else other", (unwrap, first)),
        ("if (c) { break [] u8 () => lookup(1) else 0; } else other", (unwrap, first)),
        ("if (c) [] u8 () { return lookup(1) else 0; } else other", (unwrap, first)),
        ("if (c) [] u8 () => 1 else [] u8 () => (lookup(1) else 0)", (first, unwrap)),
    ):
        else_owners("void f() { auto g = " + value + "; }", owners)

    for position in (
        "void f() { g = VALUE; }",
        "void f() { apply(VALUE); }",
        "F f() { return VALUE; }",
        "F f() => VALUE;",
        "void f() { if (outer) g = VALUE; }",
    ):
        else_owners(position.replace("VALUE", conditional), (first,))

    source = "type F = []u8(); F f(bool c, F a) => if (c) a else [] u8 () => 2 else 0;"
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 1 and [issue[-1] for issue in diagnostics(result)] == ["type.unwrap"], result.stderr.decode())

    for source, token, code in (
        ("u8 f() { if (c) return lookup() else 0; return 1; }", "else", "parse.unbraced-unwrap"),
        ("void f() { for (c) use() else break; }", "else", "parse.unbraced-unwrap"),
        ("void f() { if ready() else false {} }", "else", "parse.unwrap-head"),
        ("void f() { if ready() else { return; } }", "else", "parse.unwrap-head"),
        ("void f() { if (outer) g = " + conditional + " else 0; }", "else 0", "parse.unbraced-unwrap"),
        ("void f() { match lookup() else return { 0 => 1; else {} }; }", "else", "parse.unwrap-head"),
        ("void f() { if (auto x = lookup() else return) {} }", "else", "parse.unwrap-declaration-head"),
        ("u8 f() => lookup() else { break 0; } + 1;", "+", "parse.unwrap-operator"),
        ("Record f() => lookup() else {field = 1};", "{", "parse.unwrap-initializer"),
        ('void f() { println(lookup() else "x"; }', ";", "parse.expected-token"),
    ):
        result = run(executable, "--emit", "cst", "--literal-code", source)
        found = [(column, issue) for _, _, column, _, _, issue in diagnostics(result)]
        check(found == [(source.index(token) + 1, code)], (source, result.stderr.decode()))


def check_nested_type_groups(executable: Path) -> None:
    positions = (
        "type Alias = TYPE;",
        "void accept(TYPE value) {}",
        "TYPE? produce() => void;",
        "type Record { public TYPE field; }",
        "void cast() { auto converted = value as TYPE; }",
        "void local() { TYPE? pointer = void; }",
        "void closure() { auto fn = [] TYPE() => value; }",
        "type Applied = Box<TYPE>;",
        "type Callback = []void(TYPE);",
    )
    types = (
        ("((u8..u8)~>void)*", {"RangeType", "IteratorType", "PointerType"}),
        ("((u8)*)", {"PointerType"}),
        ("((u8~>void)[])*", {"IteratorType", "SliceType", "PointerType"}),
    )
    for written, kinds in types:
        for position in positions:
            source = position.replace("TYPE", written)
            tree, codes, _ = literal(executable, source)
            check(not codes and kinds <= {node.kind for node in tree.nodes}, f"{source}: {codes}")

    def structure(tree: Tree, source: str, index: int) -> object:
        node = tree.nodes[index]
        if node.leaf:
            return node.kind, source[slice(*node.leaf.span)]
        return node.kind, tuple(structure(tree, source, child) for child in node.children)

    target, _ = types[0]
    direct = f"type Alias = {target};"
    applied = f"type Alias = Box<{target}>;"
    direct_tree, direct_errors, _ = literal(executable, direct)
    applied_tree, applied_errors, _ = literal(executable, applied)
    check(not direct_errors and not applied_errors, f"{direct_errors}, {applied_errors}")
    declaration = child_of_kind(direct_tree, direct_tree.root, "TypeAlias")
    argument = next(index for index, node in enumerate(applied_tree.nodes) if node.kind == "ComptimeArgument")
    direct_pointer = child_of_kind(direct_tree, declaration, "PointerType")
    applied_pointer = child_of_kind(applied_tree, argument, "PointerType")
    check(structure(direct_tree, direct, direct_pointer) == structure(applied_tree, applied, applied_pointer),
          "Alias and compile-time argument parsed the same type differently")

    trait, codes, _ = literal(executable, "trait Combined = ((X | Y) & X);")
    check(not codes and sum(node.kind == "GroupedTrait" for node in trait.nodes) == 2
          and {"TraitUnion", "TraitIntersection"} <= {node.kind for node in trait.nodes}, repr(codes))
    plain, codes, _ = literal(executable, "type Plain = ((u8..u8))*;")
    check(not codes and any(node.kind == "RangeType" for node in plain.nodes), repr(codes))
    values, codes, _ = literal(executable, "void use() { (f)(x); (a) * b; }")
    check(not codes and {"CallExpression", "BinaryExpression"} <= {node.kind for node in values.nodes}, repr(codes))
    arguments, codes, _ = literal(executable, "type C = Box<((f)(x)), ((a) * b)>;")
    check(not codes and {"CallExpression", "BinaryExpression"} <= {node.kind for node in arguments.nodes}, repr(codes))


def check_arrow_after_arguments(executable: Path) -> None:
    for source, expected, argument_lists in (
        ("u8 code<type T>(T value) if small<T> => 1;", {"DeclCondition", "ExpressionBody"}, 1),
        ("u8 code(usize n) => match n { pick<true> => 2; else => 3; };", {"MatchArm"}, 1),
        ("u8 code<type T>(T value) if small<Box<T>> => 1;", {"DeclCondition", "ExpressionBody"}, 2),
        ("type N { bool op<<type U>(self, U other) if valid<U> => true; }",
         {"OperatorDecl", "DeclCondition", "ExpressionBody"}, 1),
        ("bool code() if a<b => 1 > -d;", {"DeclCondition", "ExpressionBody", "ComparisonExpression"}, 0),
        ("void code() { auto less = [] bool (u8 a, u8 b) => a < b; }",
         {"LambdaExpression", "ComparisonExpression"}, 0),
        ("void code() { f(a<b, c>-d); }", {"CallExpression", "BinaryExpression"}, 1),
    ):
        tree, codes, _ = literal(executable, source)
        check(not codes, f"{source}: unexpected diagnostics {codes}")
        kinds = [node.kind for node in tree.nodes]
        check(expected <= set(kinds) and kinds.count("ComptimeArguments") == argument_lists,
              f"{source}: unexpected syntax {kinds}")

    for expression in ("a < b > c", "max <u32>(a, b)"):
        source = f"void code() {{ {expression}; }}"
        _, codes, _ = literal(executable, source)
        check("parse.chained-operator" in codes, f"{source}: expected a chained operator diagnostic, got {codes}")


def check_cli(executable: Path) -> None:
    for source in ("", " /* comment */\r\n// final trivia"):
        tree, codes, leaves = literal(executable, source)
        check(not codes and len(leaves) == 1 and tree.nodes[tree.root].children == (0,),
              "empty/trivia file did not produce only the EOF leaf")

    invalid_syntax = "i32 broken() { return (1 + ); }\ni32 good() { return 7; }"
    tree, codes, _ = literal(executable, invalid_syntax)
    check(any(code.startswith("parse.") for code in codes), "bad nested expression did not fail")
    check(sum(tree.nodes[node].kind == "FunctionDecl" for node in tree.nodes[tree.root].children) == 2,
          "recovery lost the following declaration")

    source = "type T {\n    i32 a\n    i32 b;\n}"
    tree, codes, _ = literal(executable, source)
    check(codes == ["parse.expected-token"], f"missing member separator produced unexpected errors: {codes}")
    type_declaration = child_of_kind(tree, tree.root, "TypeDecl")
    body = child_of_kind(tree, type_declaration, "MemberBody")
    fields = [child_of_kind(tree, member, "FieldDecl")
              for member in tree.nodes[body].children if tree.nodes[member].kind == "Member"]
    check(len(fields) == 2, "missing member separator lost the following field")
    missing = tree.nodes[child_of_kind(tree, fields[0], "Missing")]
    check(missing.missing == source.index("\n", source.index("i32 a")), "misplaced missing separator")
    parsed = run(executable, "--emit", "cst", "--literal-code", source)
    check([last for _, _, _, last, _, _ in diagnostics(parsed)] == [2],
          "missing separator diagnostic moved to the valid field on the next line")

    unwrap, codes, _ = literal(executable, "void f() { x = source() else return; }")
    check(not codes, f"unexpected assignment/unwrap diagnostics: {codes}")
    function = child_of_kind(unwrap, unwrap.root, "FunctionDecl")
    block = child_of_kind(unwrap, function, "Block")
    statement = child_of_kind(unwrap, block, "ExprStmt")
    assignment = child_of_kind(unwrap, statement, "AssignmentExpression")
    right = child_of_kind(unwrap, assignment, "UnwrapExpression")
    child_of_kind(unwrap, right, "CallExpression")
    child_of_kind(unwrap, right, "UnwrapHandler")

    result = run(executable, "--emit", "cst", "--literal-code", "i32 main() { return 0; }")
    check(result.returncode == 0 and bool(records("cst", result.stdout)) and not result.stderr, "clean parse failed")
    result = run(executable, "--literal-code", invalid_syntax)
    check(not result.stdout and bool(diagnostics(result)), "normal invocation did not parse")
    result = run(executable, "--emit", "token", "--literal-code", invalid_syntax)
    check(not diagnostics(result) and bool(result.stdout), "token dump unexpectedly parsed")

    _, codes, _ = literal(executable, "i32 main() {...}")
    check(codes == ["parse.hole"], f"body hole did not produce a distinct failure: {codes}")

    with tempfile.TemporaryDirectory(dir=executable.parent) as temporary:
        folder = Path(temporary)
        invalid_file = folder / "invalid.aoo"
        good_file = folder / "good.aoo"
        destination = folder / "trees.jsonl"
        invalid_bytes = b"i32 bad = \xff;\r\n"
        good_bytes = b"i32 good = 42;\r\n"
        invalid_file.write_bytes(invalid_bytes)
        good_file.write_bytes(good_bytes)
        lexed = run(executable, "--emit", "token", invalid_file, good_file)
        diagnostics(lexed)
        parsed = run(executable, "--emit", f"cst={destination}", invalid_file, good_file)
        errors = diagnostics(parsed)
        check(not parsed.stdout and any(error[-1] == "lex.invalid-utf8" for error in errors),
              "invalid bytes or dump destination lost their CLI behavior")
        trees = read_trees(destination.read_bytes())
        names = [str(invalid_file), str(good_file)]
        check(list(trees) == names, "multi-file CST order changed")
        tokens = read_tokens(lexed.stdout)
        for name, data in zip(names, [invalid_bytes, good_bytes]):
            inspect_tree(name, data, trees[name], tokens[name])


def check_disambiguation(executable: Path) -> None:
    rules = [
        ("i32 f(i32* p) { return 2 * *p; }", {"PointerType", "BinaryExpression", "PrefixExpression"}),
        ("void f() { f<A<B>>(x); a >= b; a >> b; }", {"ComptimeArguments", "CallExpression",
                                                    "ComparisonExpression", "BinaryExpression"}),
        ("void f() { visit<Zip<Ks := u8; u16, Vs := u32>>(); a > b; a >> b; }",
         {"ComptimeArguments", "NamedComptimeArgument", "CallExpression", "ComparisonExpression", "BinaryExpression"}),
        ("void f() { T value = init; value; }", {"VariableDecl", "ExprStmt"}),
        ("i32 f() { if ready { return Point {x = 1}; } return 0; }", {"IfStmt", "Block", "ConstructionExpression"}),
        ("void f() { f(x); x[0]; T [1, 2]; }", {"CallExpression", "IndexExpression", "ConstructionExpression"}),
        ("void f() { auto a = [1, 2]; auto b = [] i32 () => 42; }", {"PositionalInitializerList", "LambdaExpression"}),
        ("[]i32(i32) callback = f; type T { op i32(i32)(~self) => f; }", {"ClosureType", "OperatorDecl", "FunctionType"}),
        ("i32 f() => if (ready) 1 else 2;", {"IfExpression", "IfHead"}),
        ("i32 f() => if (ready) 1 else 2 + 3;", {"IfExpression", "BinaryExpression"}),
        ("void f() { auto a = [... = xs, ...ys]; } trait OneOf<type... Ts> = ...|(Ts);", {"Spread", "PackExpansion", "TraitFoldExpansion"}),
        ("void f() { in iterator; bool a = Trait in Type; }", {"IterationExpression", "TraitQueryExpression"}),
        ("void f(i32 x := 1) { f(x := 2); x := 3; }", {"NamedArgument", "AssignmentExpression", "Parameter"}),
        ("bool b = A<B> == C<D>;", {"ComparisonExpression", "ComptimeArguments"}),
        ("type T if if (true) true else false [ public u8 a; ]", {"IfExpression", "MemberBody", "FieldDecl"}),
        ("type T if if (a) Flags [true].enabled else if (b) true else c [ public u8 a; ]",
         {"IfExpression", "ConstructionExpression", "MemberBody", "FieldDecl"}),
    ]
    for number, (source, expected) in enumerate(rules, 1):
        tree, codes, leaves = literal(executable, source)
        check(not codes, f"disambiguation rule {number} reported {codes}: {source}")
        kinds = descendants(tree, tree.root)
        check(expected <= kinds, f"disambiguation rule {number} lacks {sorted(expected - kinds)}")
        if number == 2:
            splits = [(left, right) for left, right in zip(leaves, leaves[1:]) if left.token == right.token]
            check(len(splits) == 1 and all(source.encode()[slice(*piece.span)] == b">" for piece in splits[0]),
                  "nested comptime close did not split the original shift token")
            malformed = "type A = B<C<D>>=x; i32 y = 4;"
            _, errors, recovery = literal(executable, malformed)
            check(bool(errors), "a type alias with a following assignment was accepted")
            groups: defaultdict[int, list[bytes]] = defaultdict(list)
            for piece in recovery:
                groups[piece.token].append(malformed.encode()[slice(*piece.span)])
            check([pieces for pieces in groups.values() if len(pieces) > 1] == [[b">", b">", b"="]],
                  "recovered >>= did not preserve the two greater slices and assignment remainder")
        if source == "i32 f() => if (ready) 1 else 2 + 3;":
            value_if = next(index for index, node in enumerate(tree.nodes) if node.kind == "IfExpression")
            child_of_kind(tree, value_if, "BinaryExpression")

    source = ("type B { bool op<< /* bound */ type V>(self, V v) => true; "
              "i32 op<<<type V>(self, V v) => 2; } type P { i32 op<<(self, u8 n) => 3; } "
              "void f(B b, P p) { B:op<<u8>(b, 1); b:op<<<u8>(b, 2); P:op<<(p, 3); }")
    _, codes, leaves = literal(executable, source)
    check(not codes, f"operator name disambiguation reported {codes}")
    parts: defaultdict[int, list[bytes]] = defaultdict(list)
    for piece in leaves:
        parts[piece.token].append(source.encode()[slice(*piece.span)])
    shifts = [pieces for pieces in parts.values() if b"".join(pieces) == b"<<"]
    check(shifts == [[b"<", b"<"], [b"<<"], [b"<<"]] * 2,
          f"only a generic less-than operator should split the shift token: {shifts}")


def check_prior_deferrals(executable: Path) -> None:
    now_syntax = {
        b"as i32;", b"u32 1st =", b"u32 yield =", b"type u8 {", b"type usize =",
        b"bool true)", b"u32 i64;", b"u64 f32 =", b"'inner :", b"f64 i = 1.;",
        b"f64 j = .5;", b"a +++ b;",
        b"...'a (xs)", b"... 'a(xs)", b"xs 'a",
    }
    expected_seen: set[bytes] = set()
    semantic = 0
    for filename, deferred in DEFERRED.items():
        annotations = source_markers((FIXTURES / filename).read_bytes())
        for snippet, reason in deferred.items():
            matching = [code.decode().strip() for tag, code in annotations.values()
                        if tag == b"Error" and snippet in code]
            check(len(matching) == 1, f"{filename}: missing deferred case for {reason}")
            source = matching[0]
            if snippet == b"u32 i64;":
                source = f"type T {{ {source} }}"
            elif snippet == b"'inner :":
                source = f"void test() {{ {source} }} }}"
            elif filename == "labels.aoo" or snippet in (b"u64 f32 =", b"a +++ b;"):
                source = f"void test() {{ {source} }}"
            _, codes, _ = literal(executable, source)
            real_errors = [code for code in codes if code != "parse.hole"]
            if snippet in now_syntax:
                expected_seen.add(snippet)
                check(bool(real_errors) and all(code.startswith("parse.") for code in real_errors),
                      f"{filename}: parser did not own {reason}: {real_errors}")
            else:
                semantic += 1
                check(not real_errors, f"{filename}: semantic deferral {reason} reported {real_errors}")
    total = sum(len(cases) for cases in DEFERRED.values())
    check(expected_seen == now_syntax and semantic + len(expected_seen) == total, "former deferrals were not fully classified")
    # The unchanged fixture contains a spaced postfix ++. With adjacency
    # fixed, the remaining complaint is about the type of the result.
    _, codes, _ = literal(executable, "void f() { auto e = a+++ b; }")
    check(not codes, f"adjacent ++ with a deferred result-type error reported {codes}")
    print(f"Round 1.1 deferrals: {len(expected_seen)} now checked by the parser, {semantic} remain semantic")


def check_module_imports_and_enum_members(executable: Path) -> None:
    source = (
        "import module geo as earth;\n"
        "import module geo:flat as plane;\n"
        "import module geo:*;\n"
        "import module geo:{flat, solid as space, extra:*};\n"
    )
    tree, codes, _ = literal(executable, source)
    check(not codes, f"module imports reported {codes}")
    imports = [child for child in tree.nodes[tree.root].children if tree.nodes[child].kind == "ImportDecl"]
    check(len(imports) == 4, "expected one declaration for each module import")
    spelling = source.encode()
    for node_id in imports:
        words = [spelling[slice(*leaf.span)] for child in tree.nodes[node_id].children
                 if (leaf := tree.nodes[child].leaf) is not None]
        check(words[:2] == [b"import", b"module"], "module import lost the module keyword")
    branch = child_of_kind(tree, imports[1], "ImportBranch")
    names = [spelling[slice(*leaf.span)] for child in tree.nodes[branch].children
             if (leaf := tree.nodes[child].leaf) is not None]
    check(names == [b"flat", b"as", b"plane"], "module alias is outside its import branch")
    for count, decl in enumerate(imports[2:3], 1):
        wildcard = child_of_kind(tree, decl, "ImportWildcard")
        check(len(tree.nodes[wildcard].children) == count, "wildcard did not preserve its star tokens")
    group = child_of_kind(tree, imports[3], "ImportList")
    check(sum(tree.nodes[node].kind == "ImportBranch" for node in tree.nodes[group].children) == 3,
          "module import list lost a branch")

    _, codes, _ = literal(executable, "import module geo:**;")
    check("parse.expected-token" in codes, f"removed recursive wildcard reported {codes}")

    tree, codes, _ = literal(executable, "import module geo:* as shapes; u8 following = 1;")
    check(codes == ["parse.wildcard-alias"], f"wildcard alias reported {codes}")
    child_of_kind(tree, tree.root, "VariableDecl")

    tree, codes, _ = literal(executable, "enum E { X, Y(T) f(self) => y; }")
    check(not codes, f"function return type after enum variant reported {codes}")
    body = child_of_kind(tree, child_of_kind(tree, tree.root, "EnumDecl"), "EnumBody")
    kinds = [tree.nodes[child].kind for child in tree.nodes[body].children]
    check(kinds == ["Token", "VariantDecl", "Token", "Member", "Token"], "Y(T) belongs to the method")
    member = child_of_kind(tree, body, "Member")
    child_of_kind(tree, child_of_kind(tree, member, "FunctionDecl"), "FunctionType")

    for signature in ("bool f(self)", "Some<Z> f(self)", "T(u8) f(self)", "T f<type U>(self)", "(T) f(self)"):
        tree, codes, _ = literal(executable, f"enum A {{ X(u8), Y\n {signature} => y; }}")
        check(not codes, f"enum member {signature} after a variant without a comma reported {codes}")
        enum_decl = child_of_kind(tree, tree.root, "EnumDecl")
        body = child_of_kind(tree, enum_decl, "EnumBody")
        body_children = [tree.nodes[node].kind for node in tree.nodes[body].children]
        check(body_children == ["Token", "VariantDecl", "Token", "VariantDecl", "Member", "Token"],
              "enum variants and the following member were grouped incorrectly")
        member = child_of_kind(tree, body, "Member")
        child_of_kind(tree, member, "FunctionDecl")

    for tail in ("}", ", Z }", " bool f(self) => true; }"):
        tree, codes, _ = literal(executable, f"enum A {{ X, Y (T){tail}")
        check(not codes, f"separated enum payload reported {codes}")
        payloads = [node for node in tree.nodes if node.kind == "VariantDecl"
                    and any(tree.nodes[child].kind == "NamedType" for child in node.children)]
        check(len(payloads) == 1 and len(payloads[0].children) == 4,
              "separated enum payload lost a delimiter or its type")


def check_enum_body_order(executable: Path) -> None:
    order_error = "parse.enum-member-order"
    message = "Write this member after the variants."

    def parts(source: str) -> tuple[list[str], list[str], list[str]]:
        tree, codes, _ = literal(executable, source)
        body = child_of_kind(tree, child_of_kind(tree, tree.root, "EnumDecl"), "EnumBody")
        variants, members = [], []
        for child in tree.nodes[body].children:
            node = tree.nodes[child]
            if node.kind == "VariantDecl":
                name = tree.nodes[node.children[0]].leaf
                assert name is not None, f"Missing variant name in {source}"
                variants.append(source[slice(*name.span)])
            elif node.kind != "Token":
                members.append(node.kind)
        return variants, members, codes

    for body, marker, variants in (
        ("u8 f() => 1; A, B", "f()", ["A", "B"]),
        ("A u8 f() => 1; B, C", "f()", ["A", "B", "C"]),
        ("A, dup = auto; B", "dup", ["A", "B"]),
        ("private: A, B", "private", ["A", "B"]),
        ("u8 f() => 1; u8 g() => 2; A, B", "f()", ["A", "B"]),
        ("dup = auto; u8 f() => 1; A, B", "f()", ["A", "B"]),
        ("u8 f() => 1; A", "f()", ["A"]),
        ("A, u8 f() => 1; else: B(u8) = 3, C", "f()", ["A", "B", "C"]),
        ("A u8 f() => 1; B, C u8 g() => 2; D, E", "f()", ["A", "B", "C", "D", "E"]),
    ):
        variant = variants[0] if body.startswith("private:") else variants[-1]
        use = f" E choose() => E:{variant};"
        if "f()" in body:
            use += " u8 call() => E:f();"
        source = f"enum E as u8 {{ {body} }}" + use
        found, nodes, codes = parts(source)
        check(found == variants and codes == [order_error], (source, found, nodes, codes))
        result = run(executable, "--emit", "types", "--literal-code", source)
        issues = [(header[1], int(header[2]), int(header[3]), header[6], header[7], text)
                  for header, text in diagnostic_messages(result)]
        expected = [("<literal-code>", 1, source.index(marker) + 1, "error", order_error, message)]
        check(result.returncode == 1 and issues == expected, result.stderr.decode())
        if "else:" in body:
            check("FailureSection" in nodes, nodes)

    for unfinished in ("u8", "na"):
        source = f"enum E {{ A, B u8 f() => 1; {unfinished} }}"
        variants, nodes, codes = parts(source)
        check(variants == ["A", "B"] and codes == ["parse.expected-name"], (source, variants, nodes, codes))

    for policy in ("dup = auto;", "dup = auto if T:type:dup_auto;"):
        variants = "A(T), B"
        method = "bool isB(self) => self == B;"
        before = f"enum E<type T> {{ {policy} {variants} {method} }}"
        after = f"enum E<type T> {{ {variants} {policy} {method} }}"
        for source in (before, after):
            check(parts(source) == (["A", "B"], ["DupDecl", "Member"], []), source)
            result = run(executable, "--emit", "mir", "--literal-code", source + " E<u8> copy(E<u8> e) => dup e;")
            check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    repeated = "enum E { dup = auto; A, B dup = auto; }"
    result = run(executable, "--emit", "types", "--literal-code", repeated)
    check([(issue[2], issue[-1]) for issue in diagnostics(result)] == [(repeated.rindex("dup") + 1, "own.duplicate-dup")],
          result.stderr.decode())
    split = "enum E { A, B } enum E { dup = auto; } E copy(E value) => dup value;"
    result = run(executable, "--emit", "mir", "--literal-code", split)
    check(result.returncode == 0 and not result.stderr, result.stderr.decode())

    bad_method = "enum E { u8 f() => true; A, B } E choose() => B;"
    result = run(executable, "--emit", "types", "--literal-code", bad_method)
    check([issue[-1] for issue in diagnostics(result)] == [order_error, "type.mismatch"], result.stderr.decode())


def check_revised_syntax(executable: Path) -> None:
    for source in (
        "void f() { a[..]; a[1..]; a[..3]; a[..=3]; a[1..=3]; a[b[..].len()..]; }",
        "type R = T..=U; type S = T..U; type I = T~>^; type F = ^();",
        "^() callback = abort; void f([]^() stop) { auto g = [] ^() => stop(); }",
        "void f() { auto! [void, x, void] = a; }",
        "void f() { auto! {o = owner, count,} = account; }",
        "trait Convert<T*> in Wrapper<type T> { T* f(self) => &self.value; }",
        "trait Trait in Buffer<usize N> {}",
        "type V { V op+(self, u8!* out) => self; void op++(self!) {} op u8(~self) => 0; }",
        "enum E {} enum E { A } type Unit {}",
    ):
        _, codes, _ = literal(executable, source)
        check(not codes, f"valid syntax reported {codes}: {source}")
    for source, expected in (
        ("auto r = ..;", "parse.range-bounds"), ("auto r = 2..;", "parse.range-bounds"),
        ("void f() { a[(..n)]; }", "parse.range-bounds"), ("void f() { a[g(..2)]; }", "parse.range-bounds"),
        ("void f() { a[n..=]; }", "parse.range-inclusive-end"), ("void f() { for ..3 {} }", "parse.range-bounds"),
        ("type R = ..T;", "parse.range-type-bounds"), ("type R = T..;", "parse.range-type-bounds"),
        ("void f() { auto [void, void] = a; }", "parse.empty-destructuring"),
        ("void f() { auto {void} = a; }", "parse.named-destructuring-void"),
        ("void f() { auto {o = other.owner, count} = a; }", "parse.destructuring-field"),
        ("void f() { auto {o = call(a, b), count} = a; }", "parse.destructuring-field"),
        ("void f() { auto {o =, count} = a; }", "parse.destructuring-field"),
        ("void f() { auto {o = void} = a; }", "parse.destructuring-field"),
        ("trait Convert<type U> in Plain {}", "parse.trait-argument-parameter"),
        ("void f(^ x) {}", "parse.noreturn-context"), ("type T = ^;", "parse.noreturn-context"),
        ("void f() { void x = g(); }", "parse.void-storage"), ("type T { void[2] x; }", "parse.void-storage"),
        ("type V { V op+(~self, V x) => x; }", "parse.operator-transfer"),
        ("type V { V op+(self, V! x) => x; }", "parse.operator-mutability"),
    ):
        tree, codes, _ = literal(executable, source + " u8 after() => 1;")
        check(codes == [expected], f"{source}: expected {expected}, received {codes}")
        check(tree.nodes[tree.nodes[tree.root].children[-2]].kind == "FunctionDecl", "lost declaration after recovery")


NESTING_LIMIT = 1024
NESTING_DIAGNOSTIC = "The code is nested more than 1024 levels deep."
WRONG_TYPE = "\nu8 wrong = true;"


@dataclass(frozen=True)
class NestingCase:
    prefix: str
    value: str
    suffix: str
    enclosing: int = 0
    first_kind: str | None = None

    def source(self, depth: int) -> str:
        groups = depth - self.enclosing
        return self.prefix + "(" * groups + self.value + ")" * groups + self.suffix

    def failure_site(self) -> tuple[int, int]:
        return self.prefix.count("\n") + 1, len(self.prefix.rsplit("\n", 1)[-1]) + NESTING_LIMIT + 1 - self.enclosing


DEFAULT_DEPTH = NestingCase("void f(u8 x := ", "1", ") {}\nvoid g() { f(); }")
CONDITION_DEPTH = NestingCase(
    "void f<u8 N>() if if (", "true", ") { yield true; } else { yield false; } {}", 1,
)
TYPE_CONDITION_DEPTH = NestingCase("type T if ", "true", " {}\nvoid g(T x) {}", first_kind="TypeDecl")
TYPE_DEFAULT_DEPTH = NestingCase("type T<u8 N := ", "1", "> {}\nvoid g(T x) {}", 1, "TypeDecl")
ALIAS_DEFAULT_DEPTH = NestingCase("type T<usize N := ", "1", "> = u8[N];\nvoid g(T x) {}", 1, "AliasDecl")


def check_depth_diagnostics(
    executable: Path, source: str, expected: list[tuple[int, int, str]], *emit: str,
) -> None:
    result = run(executable, "--literal-code", source, "--emit", "ir", *emit)
    actual: list[tuple[int, int, str]] = []
    for match, message in diagnostic_messages(result):
        line = match[0]
        check(match[6] == "error", f"unexpected diagnostic: {line}")
        site = int(match[2]), int(match[3]), match[7]
        if match[7] == "parse.nesting-depth":
            check(message == NESTING_DIAGNOSTIC and not match[4], f"wrong depth message or range: {line}")
            check(source.splitlines()[site[0] - 1][site[1] - 1] == "(", f"depth error must point at '(': {line}")
        actual.append(site)
    check(result.returncode == int(bool(expected)), f"wrong exit code {result.returncode}: {actual!r}")
    check(actual == expected, f"expected {expected!r}, got {actual!r}")


def check_nesting_recovery(executable: Path) -> None:
    too_deep = "(" * (NESTING_LIMIT + 32) + "xs" + ")" * (NESTING_LIMIT + 32)
    for body in (f"take(...({too_deep}));", f"auto n = ...+({too_deep});"):
        _, codes, _ = literal(executable, "void take(i32... values) {}\n"
                              + f"void bad(i32... xs) {{ {body} }}\n"
                              + "void recovered(i32... xs) { take(...xs); }")
        check(codes == ["parse.nesting-depth"], f"expansion depth leaked past recovery: {codes}")

    cases = {
        "parameter type": NestingCase("void f(", "u8", " x) {}\nvoid g() { f(0); }"),
        "parameter default": DEFAULT_DEPTH,
        "compile-time parameter default": NestingCase(
            "void f<u8 N := ", "1", ">() {}\nvoid g() { f<0>(); }", 1,
        ),
        "enum tag": NestingCase("enum E { A = ", "1", ", B }\nvoid g(E arg) {}", 1),
        "declarator list": NestingCase("u8 a = ", "1", ", b = 1;\nu8 caller() => b;"),
        "initializer list comma": NestingCase(
            "u8[2] a = [", "1", ", 2], b = [1, 2];\nu8 caller() => b[0];", 1,
        ),
        "compile-time argument comma": NestingCase(
            "u8 pick<u8 A, u8 B> = B;\nu8 a = pick<", "1", ", 2>, b = 1;\nu8 caller() => b;", 1,
        ),
        "adjacent comparison": NestingCase(
            "bool caller(bool condition) { bool a = if (", "condition", ") 1<2 else true, b = true; return b; }", 1,
        ),
        "if condition": CONDITION_DEPTH,
        "match condition": NestingCase(
            "void f<u8 N>() if match ", "0u8", " { 0 { yield true; } else { yield false; } } {}", 1,
        ),
        "expression body after condition": NestingCase(
            "u8 f<u8 N>() if if (", "true", ") { yield true; } else { yield false; } => 1;", 1,
        ),
        "function body": NestingCase("u8 f() => ", "1", ";\nu8 g() => f();"),
        "type alias": NestingCase("type T = ", "u8", ";\nvoid g(T x) {}", first_kind="AliasDecl"),
        "type condition": TYPE_CONDITION_DEPTH,
        "type parameter default": TYPE_DEFAULT_DEPTH,
        "alias parameter default": ALIAS_DEFAULT_DEPTH,
        "positional type condition": NestingCase(
            "type T<u8 N> if (if (", "true", ") true else false) [ public u8 a; ]\n"
            "type T<u8 N> []\nvoid g(T<1> x) {}",
            2, "TypeDecl",
        ),
        "dependent type body": NestingCase(
            "type T<usize N := ", "1", "> if N > 0 [ public u8[N] data; ]\ntype T<usize N := 1> []\nvoid g(T x) {}",
            1, "TypeDecl",
        ),
        "positional type field": NestingCase(
            "type T [ public ", "u8", " x; ]\ntype T []\nvoid g(T x) {}", 1, "TypeDecl",
        ),
    }
    with tempfile.TemporaryDirectory(dir=executable.parent) as directory:
        token, cst, ast = (Path(directory) / stage for stage in ("token", "cst", "ast"))
        dumps = tuple(arg for path in (token, cst, ast) for arg in ("--emit", f"{path.name}={path}"))
        for label, case in cases.items():
            try:
                check_depth_diagnostics(executable, case.source(NESTING_LIMIT), [])
                deep = case.source(NESTING_LIMIT + 1)
                limit = (*case.failure_site(), "parse.nesting-depth")
                check_depth_diagnostics(executable, deep, [limit])
                source = deep + WRONG_TYPE
                check_depth_diagnostics(executable, source, [limit, (source.count("\n") + 1, 12, "type.mismatch")], *dumps)
                path = "<literal-code>"
                inspect_tree(path, source.encode(), read_trees(cst.read_bytes())[path], read_tokens(token.read_bytes())[path])
                file, = records("ast", ast.read_bytes())
                decls = array_field(file.get("decls"))
                following = [object_fields(decls[int_field(object_fields(ref).get("index"))])
                             for ref in array_field(file.get("declarations"))]
                if case.first_kind:
                    check(following and following[0].get("kind") == case.first_kind, f"expected a recovered {case.first_kind}")
                check(sum(decl.get("kind") == "VariableDecl" and decl.get("begin") == len(deep) + 1
                          and decl.get("end") == len(source) for decl in following) == 1,
                      "the declaration after recovery must occur exactly once in the AST")
            except ValueError as error:
                raise ValueError(f"{label}: {error}") from error

    default = DEFAULT_DEPTH.source(NESTING_LIMIT + 1)
    enumeration = cases["enum tag"].source(NESTING_LIMIT + 1).replace("void g(", "void useEnum(")
    combined = default + "\n" + enumeration + WRONG_TYPE + "\nu8 unknown() => missing;"
    check_depth_diagnostics(executable, combined, [
        (*DEFAULT_DEPTH.failure_site(), "parse.nesting-depth"),
        (5, 12, "type.mismatch"),
        (6, 17, "type.unknown-name"),
    ])
    record = NestingCase("type T if ", "true", " { public u8 a; }\nu8 read(T x) => x.a;")
    check_depth_diagnostics(executable, default + "\n" + record.source(NESTING_LIMIT + 1) + WRONG_TYPE,
                            [(*DEFAULT_DEPTH.failure_site(), "parse.nesting-depth"), (5, 12, "type.mismatch")])
    first = NestingCase("u8 a = ", "1", ", ")
    second = NestingCase("b<u8 N := ", "1", "> = N, c = 1;\nu8 caller() => c;", 1)
    check_depth_diagnostics(executable, first.source(NESTING_LIMIT + 1) + second.source(NESTING_LIMIT + 1) + WRONG_TYPE,
                            [(*first.failure_site(), "parse.nesting-depth"), (3, 12, "type.mismatch")])
    prefix = "u8 f() => "
    check_depth_diagnostics(executable, prefix + "(" * (NESTING_LIMIT + 1) + "1;",
                            [(1, len(prefix) + NESTING_LIMIT + 1, "parse.nesting-depth")])
    print("Nesting depth boundaries and declaration recovery passed")


def check_corpus(executable: Path, details: bool) -> None:
    paths = sorted(ROOT.glob("tests/**/*.aoo"))
    check(bool(paths), "design corpus is missing")
    lexed = run(executable, "--emit", "token", *paths)
    diagnostics(lexed)
    parsed = run(executable, "--emit", "cst", *paths)
    diagnosed = diagnostics(parsed)
    tokens = read_tokens(lexed.stdout)
    trees = read_trees(parsed.stdout)
    check(list(trees) == [str(path) for path in paths], "CST corpus paths are missing or reordered")
    annotations: dict[str, set[int]] = {}
    design_root = ROOT / "tests"
    for path in paths:
        name = str(path)
        data = path.read_bytes()
        inspect_tree(name, data, trees[name], tokens[name])
        if design_root in path.parents:
            annotations[name] = {line for line, (tag, _) in source_markers(data).items() if tag == b"OK"}
    unexpected = [
        f"{Path(path).relative_to(ROOT).as_posix()}:{last}: {code}"
        for path, _, _, last, _, code in diagnosed
        if code.startswith("parse.") and code != "parse.hole" and last in annotations.get(path, set())
    ]

    lexical = sum(code.startswith("lex.") for _, _, _, _, _, code in diagnosed)
    holes = sum(code == "parse.hole" for _, _, _, _, _, code in diagnosed)
    syntax = sum(code.startswith("parse.") and code != "parse.hole" for _, _, _, _, _, code in diagnosed)
    check(lexical + holes + syntax == len(diagnosed), "unexpected diagnostic phase in CST corpus")
    print(f"Reconstructed {len(paths)} design and example files from their CSTs")
    print(f"Corpus diagnostics: {lexical} lexical, {syntax} syntax, {holes} holes")
    if details:
        print(parsed.stderr.decode("utf-8"), end="")
    check(not unexpected, "unexpected syntax diagnostics on design lines marked OK:\n" + "\n".join(unexpected))


def check_ignored_modifier_positions(executable: Path) -> None:
    warning = "parse.ignored-compiler-identifier"
    templates = (
        ("@ u8 a = 1; @ u8 b = 2; @", True),
        ("if true { @ u8 a = 1; @ u8 b = 2; @ }", True),
        ("void g() { @ u8 a = 1; @ u8 b = 2; @ }", True),
        ("void f(@ u8 a, @ u8 b, @) {}", True),
        ("type M { void f(self, @ u8 a, @ u8 b, @) {} }", True),
        ("void g() { auto f = []void(@ u8 a, @ u8 b, @) {}; }", True),
        ("void g(u8 a, u8 b) { auto f = [@ a, @ b, @]void() {}; }", True),
        ("type T { @ u8 a; @ u8 b; @ }", True),
        ("type T [ @ u8 a; @ u8 b; @ ]", True),
        ("type T [@]", True),
        ("type T { public: @ u8 a; private: @ u8 b; @ }", True),
        ("type T { public: @ }", True),
        ("type T { private: @ }", True),
        ("trait T { @ u8 a(self); @ u8 b(self); @ }", True),
        ("trait T { u8 a(self); u8 b(self); } trait T in u8 { @ u8 a(self) => 1; @ u8 b(self) => 2; @ }", True),
        ("enum E { @ A, @ B @ }", True),
        ("enum E { @ A, else: @ B @ }", True),
        ("enum E { A, @ u8 f() => 1; @ u8 g() => 2; @ }", True),
        ("void f(@) {}", True),
        ("void g() { auto f = [@]void() {}; }", True),
        ("void g() { @ }", True),
        ("if true { @ }", True),
        ("void g(bool c) { if (c) @ return; }", True),
        ("@;", False),
        ("void f(@, u8 a) {}", False),
        ("void g() { auto f = [@, u8 n = 1]void() {}; }", False),
        ("void g() { @; }", False),
        ("void g(bool c) { if (c) @}", False),
        ("type T { u8 a; @; }", False),
    )
    extensions = (("#v:x", ("#v:x",)), ("#v:x(a b)", ("#v:x",)), ("#v:x #v:y(2)", ("#v:x", "#v:y")))

    def issues(source: str, at: int = 0, inserted: int = 0) -> tuple[int, list[tuple[int, str, str, str]], list[str]]:
        result = run(executable, "--emit", "types", "--literal-code", source)
        retained, ignored = [], []
        for header, message in diagnostic_messages(result):
            position = int(header[3]) - 1
            if header[7] == warning:
                ignored.append(message)
            else:
                if position >= at + inserted:
                    position -= inserted
                retained.append((position, header[6], header[7], message))
        return result.returncode, retained, ignored

    for template, valid in templates:
        plain = template.replace("@", "")
        status, expected, _ = issues(plain)
        check(status == int(not valid), (plain, expected))
        for index, marker in enumerate(i for i, char in enumerate(template) if char == "@"):
            at = marker - index
            for extension, names in extensions:
                inserted = extension + " "
                source = plain[:at] + inserted + plain[at:]
                actual, retained, ignored = issues(source, at, len(inserted))
                check((actual, retained, ignored) == (status, expected, [f"Ignoring the compiler extension `{name}`." for name in names]),
                      (source, expected, retained, ignored))

    broken = "#v:unclosed(4\n#v:next u8 kept = 1;"
    result = run(executable, "--emit", "types", "--literal-code", broken)
    check([(int(header[2]), header[7]) for header, _ in diagnostic_messages(result)]
          == [(1, "parse.compiler-modifier-brackets"), (2, warning)] and b'"name":"kept"' in result.stdout,
          result.stderr.decode())


def check_compiler_identifier_positions(executable: Path) -> None:
    def expect(source: str, path: str, message: str) -> None:
        result = run(executable, "--emit", "types", "--literal-code", source)
        actual = [(int(header[2]), int(header[3]), header[6], header[7], text)
                  for header, text in diagnostic_messages(result)]
        expected = [(1, source.index(path) + 1, "error", "parse.compiler-declaration", message)]
        underlines = [line.split("|", 1)[1].strip() for line in result.stderr.decode().splitlines()
                      if line.lstrip().startswith("|")]
        check(result.returncode == 1 and actual == expected and underlines == ["^" + "~" * (len(path) - 1)],
              (source, result.stderr.decode()))

    for spelling in ('#error("fail")', '#error_if(true, "fail")', '#build:flag("flag")', '#arith:wrapping(3)', '#target:os', '#target'):
        path = spelling.split("(")[0]
        modifier = f"`{path}` is neither a type nor a modifier."
        type_error = f"`{path}` isn't a type."
        expect(f"void f({spelling}) {{}}", path, modifier)
        expect(f"u8 f({spelling} u8 a) => a;", path, modifier)
        expect(f"type M {{ {spelling}; u8 field; }}", path, modifier)
        expect(f"enum E {{ A, else: {spelling} B }} E f() => E:B;", path, modifier)
        expect(f"void f(u8 a) {{ auto g = [{spelling} a]u8() => a; }}", path, modifier)
        expect(f"type L = {spelling};", path, type_error)
        expect(f"void f() {{ auto a = 1 as {spelling}; }}", path, type_error)
        expect(f"enum E {{ A({spelling}), B }}", path, type_error)
        expect(f"enum E as {spelling} {{ A }}", path, type_error)
        expect(f"void f() {{ auto a = []{spelling} () {{}}; }}", path, type_error)
    for spelling in ('#eror("fail")', '#target:missing(3)', '#aoo:missing:here(3)'):
        path = spelling.split("(")[0]
        message = f"The compiler does not provide `{path}`."
        expect(f"u8 f({spelling} u8 a) => a;", path, message)
        expect(f"{spelling}; u8 f() => 1;", path, message)
        expect(f"type L = {spelling};", path, message)
    expect('void f() { auto a = 1 as #vendor:Vec(3); }', '#vendor:Vec', 'The compiler does not provide `#vendor:Vec`.')
    for condition, expected in (("true", ["parse.compiler-declaration", "type.unknown-name", "parse.compiler-declaration"]), ("false", [])):
        source = (f"void f() {{ if {condition} {{ auto a = 1 as #vendor:Vec(3); auto b = missing; }} }} "
                  f'if {condition} {{ #build:flag(#vendor:option); u8 good = 1; }}')
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(sorted(issue[-1] for issue in diagnostics(result)) == sorted(expected), (source, result.stderr.decode()))
    for spelling in ('#build:flag("flag")', '#arith:wrapping(3)', '#target:os', '#target'):
        path = spelling.split("(")[0]
        expect(f"{spelling} u8 f() => 1;", path, f"`{path}` is neither a type nor a modifier.")

    for source in (
        "void f(#target:Os a, #target:Os* b, #target:Os:enum:TagType c) {}",
        "void f(#target:os:enum:TagType a, type(#target:os) b) {}",
        "type K<#target:Os P> {} type Use = K<#target:os>;",
        'type K<bool B> {} type Use = K<#build:flag("x")>;',
        'void f(u8[#arith:wrapping(3)] a) {}',
        'void f() { #target:os; } bool matched() => #target:os == Windows;',
        '#error_if(false); void f() { #error_if(false, "text"); }',
    ):
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(result.returncode == 0 and not result.stderr, (source, result.stderr.decode()))
    for source in ('#error("message");', 'void f() { #error("message"); }'):
        result = run(executable, "--emit", "types", "--literal-code", source)
        check([(header[7], text) for header, text in diagnostic_messages(result)] == [("type.compiler-error", "message")],
              (source, result.stderr.decode()))
    for source in (
        'export #v:x u8 a;', 'type T { public #v:x u8 a; }',
        'void f(u8 a) {} void g() { f(#v:x); }',
        'void f(bool a) { match a { #v:x true => void; else => void; } }',
    ):
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(result.returncode == 1 and all(header[7] != "parse.ignored-compiler-identifier" for header, _ in diagnostic_messages(result)),
              (source, result.stderr.decode()))


def check_foreign_argument_text(executable: Path) -> None:
    warning = "parse.ignored-compiler-identifier"
    brackets = "parse.compiler-modifier-brackets"
    contexts = (
        "EXT\nu8 item = 1;",
        "type T {\nEXT\nu8 field;\n}",
        "void f(\nEXT\nu8 a\n) {}",
        "void f() {\nEXT\nu8 a = 1;\n}",
    )
    samples = (
        ("@ $ ` \\ # “x” … \x01 \u00a0", warning),
        (r'''"\d+" "\u" 'ab' c"\0" f"{@}"''', warning),
        ('''f"{nested(")")}" fr#"{nested(r#"["#)}"#''', warning),
        ("0x 08 0b12 cafe\u0301", warning),
        ('''"(" ')' r#"("# /* ( */''', warning),
        ('an "open quote', warning),
        ("';:", warning),
        ('f"{\n}', warning),
        ('''~!@#$%^&*()_+{}\\|[]\\;':",./<>?"''', warning),
        ("(]", brackets),
        ("{ ( }", brackets),
        ('r#"(', "lex.unterminated-literal"),
        ("/* open", "lex.unterminated-comment"),
    )
    for template in contexts:
        for argument, expected in samples:
            source = template.replace("EXT", f"#foreign:text({argument})") + "\nu8 kept() => 2;"
            result = run(executable, "--emit", "cst", "--literal-code", source)
            actual = [header[7] for header, _ in diagnostic_messages(result)]
            parsed = read_trees(result.stdout)["<literal-code>"]
            named = [node.leaf for node in parsed.nodes if node.leaf is not None
                     and source.encode()[slice(*node.leaf.span)] == b"kept"]
            check(actual == [expected] and len(named) == 1, (source, result.stderr.decode()))
            check(sum(parsed.nodes[child].kind == "FunctionDecl" for child in parsed.nodes[parsed.root].children)
                  == 1 + template.startswith("void"), (source, result.stderr.decode()))
            check(result.returncode == int(expected != warning), (source, result.stderr.decode()))

    units = ["@", "$", "`", "\\", "#", "“", "”", "…", "\x01", "\u00a0"]
    source = f"#v:text({' '.join(units)}) u8 kept = 1;"
    result = run(executable, "--emit", "token", "--literal-code", source)
    found = [token["spelling"] for token in read_tokens(result.stdout)["<literal-code>"] if token["kind"] == "Invalid"]
    check(result.returncode == 0 and not result.stderr and found == units, (found, result.stderr.decode()))

    for source, codes in (
        (r'''u8 f() => #foreign:text(@ "\d" f"{@}" 0x);''', ["type.compiler-item"]),
        ("#v:type(u8) u8 a = 1;", ["parse.compiler-declaration"]),
        ("#v:text(\nu8 kept = 1;", [brackets]),
        ("#v:text(\nu8 kept() => 2;\n/* open", [brackets, "lex.unterminated-comment"]),
        ("#v:text(\ufeff) u8 kept = 1;", ["lex.misplaced-bom", warning]),
    ):
        result = run(executable, "--emit", "types", "--literal-code", source)
        check([header[7] for header, _ in diagnostic_messages(result)] == codes, (source, result.stderr.decode()))

    with tempfile.TemporaryDirectory(dir=executable.parent) as temporary:
        path = Path(temporary) / "foreign-utf8.aoo"
        path.write_bytes(b"#v:text(\xff\x00) u8 kept = 1;")
        result = run(executable, "--emit", "types", path)
        check([header[7] for header, _ in diagnostic_messages(result)] == ["lex.invalid-utf8", warning], result.stderr.decode())
        check(b'"name":"kept"' in result.stdout, result.stdout)

    random = Random(20270102)
    pieces = ('@', '$', '`', '\\', '#', '…', 'φ', '\u00a0', '0b12', 'a < b > c', '[]', '(4)', '{ @ }', '"{"', "'ab'", 'r#"]"#', '/* [ */')
    modifiers = [f"#foreign:text({' '.join(random.choices(pieces, k=random.randrange(1, 28)))})" for _ in range(36)]
    source = "\n".join(modifiers + ["u8 kept = 1;"])
    result = run(executable, "--emit", "types", "--literal-code", source)
    check(result.returncode == 0 and b'"name":"kept"' in result.stdout
          and [(header[7], message) for header, message in diagnostic_messages(result)]
          == [(warning, f"Ignoring the compiler extension `#foreign:text` in {len(modifiers)} places.")], result.stderr.decode())


def check_foreign_text_in_discarded_branches(executable: Path) -> None:
    lexical = "lex.reserved-character"
    for template, selected, discarded in (
        ('if COND { #v:code @decorated "\\d" 0x }', "true", "false"),
        ('void f() { if COND { #v:code @decorated "\\d" 0x } }', "true", "false"),
        ('void f() { auto a = if (COND) { #v:code @decorated "\\d" 0x yield 1; } else 0; }', "true", "false"),
        ('enum E { A, B } void f() { match COND { A { #v:code @decorated "\\d" 0x } else {} }; }', "E:A", "E:B"),
    ):
        for condition, active in ((selected, True), (discarded, False)):
            source = template.replace("COND", condition)
            result = run(executable, "--emit", "types", "--literal-code", source)
            codes = [header[7] for header, _ in diagnostic_messages(result) if header[6] == "error"]
            check(result.returncode == int(active)
                  and ({lexical, "lex.unknown-escape", "lex.missing-base-digits"} <= set(codes) if active else not codes),
                  (source, result.stderr.decode()))

    for source, code in (
        ('void f() { if false { @decorated } }', lexical),
        ('void f() { if false { #v:code "unterminated\n} }', "lex.literal-line-break"),
        ('if false { #v:code \ufeff }', "lex.misplaced-bom"),
        ('void f() { if false { #v:code ( } }', "parse.expected-token"),
    ):
        result = run(executable, "--emit", "types", "--literal-code", source)
        check(result.returncode == 1 and code in [header[7] for header, _ in diagnostic_messages(result)],
              (source, result.stderr.decode()))

    generic = 'void f<type T>() { if T == u8 { #v:code @decorated "\\d" 0x } }'
    for call, status in (("", 0), ("void g() { f<u16>(); }", 0), ("void g() { f<u8>(); }", 1)):
        result = run(executable, "--emit", "types", "--literal-code", generic + call)
        codes = [header[7] for header, _ in diagnostic_messages(result) if header[6] == "error"]
        check(result.returncode == status and (lexical in codes if status else not codes), result.stderr.decode())


def check_compiler_message_types(executable: Path) -> None:
    generic = (
        ('void a<type T>(T r) { #error("unsupported: ", type(r)); }', 'a(1u8);', 'unsupported: u8'),
        ('void b<type T>(T r) { #error(u8*, T[], []void(u8)); }', 'b(1u8);', 'u8*u8[][]void(u8)'),
        ('void c<type T>(T r) { #error(f"{type(r)} is unsupported"); }', 'c(1u8);', 'u8 is unsupported'),
        ('void d<type... Ts>(Ts... rs) { #error(...type(rs)); }', 'd(1u8, 2u16);', 'u8u16'),
    )

    def expect(source: str, stage: str, issues: list[tuple[int, str, str, str]]) -> None:
        result = run(executable, '--emit', stage, '--literal-code', source)
        actual = [(int(match[3]), match[6], match[7], message.splitlines()[0])
                  for match, message in diagnostic_messages(result)]
        check(result.returncode == int(any(issue[1] == 'error' for issue in issues)) and actual == issues,
              source + '\n' + result.stderr.decode())

    for definition, call, message in generic:
        expect(definition, 'mir', [])
        source = f'{definition} void use() {{ {call} }}'
        expect(source, 'mir', [(source.index('#error') + 1, 'error', 'type.compiler-error', message)])

    for source in ('void d(u8 q) { #error_if(false, type(q)); }',
                   'void d(u8 q) { #error_if(false, f"{type(q)}"); }',
                   '#error_if(false, u8*, f"{u16*}");'):
        expect(source, 'mir', [])

    for source, message in (
        ('void f(u8 q) { #error_if(true, f"{type(q)}:", type(q)); }', 'u8:u8'),
        ('type Box<type T> {} void f(u8 r) { #error(Box<type(r)>, ",", u8[4], ",", type(r):type:name); }',
         'Box<u8>,u8[4],u8'),
        ('#error_if(true, []void(u8*));', '[]void(u8*)'),
        ('#error_if(true, u8(u8*));', 'u8(u8*)'),
    ):
        expect(source, 'mir', [(source.index('#error') + 1, 'error', 'type.compiler-error', message)])

    discarded = 'void f() { if (false) { #error(u8*, f"{u16[]}"); } }'
    expect(discarded, 'mir', [(discarded.index('#error') + 1, 'warning', 'flow.unreachable',
                              'Unreachable code. The condition is always false.')])

    message = 'A type expression requires a type-bearing context.'
    for source, mark in (
        ('void f() { #error_if(u8*, "a"); }', ';'),
        ('void sink(u8 n) {} void f() { sink(u8*); }', ';'),
        ('void print(u8 n) {} void f(u8 r) { print(f"{type(r)}"); }', '}'),
        ('void print(u8 n) {} void f(u8 r) { #error_if(false, print(f"{type(r)}")); }', '}'),
        ('type A { void sink(self, u8 n) {} void f(self) { #error_if(false, self.sink(u8*)); } }', ');'),
    ):
        location = source.index(mark, source.index('u8*') if 'u8*' in source else source.index('type(r)'))
        expect(source, 'cst', [(location + 1, 'error', 'parse.type-as-value', message)])

    # At the message boundary a syntactically valid function type is allowed.
    # Once the name resolves to a function, its type-only argument is still invalid.
    for message in ('sink(type(q))', 'f"{sink(u8*)}"'):
        source = f'void sink(u8 n) {{}} void p(u8 q) {{ #error_if(true, {message}); }}'
        expect(source, 'mir', [
            (source.rindex('sink') + 1, 'error', 'type.compiler-message',
             'Each diagnostic piece must denote a type, a trait or supported compile-time value.'),
            (source.rindex('sink') + len('sink(') + 1, 'error', 'type.unresolved-check',
             'The compiler could not determine the type of this expression.'),
        ])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    add_jobs(parser)
    parser.add_argument("--probes-only", action="store_true", help="Skip corpus traversal.")
    parser.add_argument("--details", action="store_true", help="Print corpus diagnostics.")
    options = parser.parse_args(namespace=Options())
    executable = options.executable.resolve()
    if not executable.is_file():
        parser.error(f"executable not found: {executable}")
    checks = CheckRunner(options.jobs)
    tasks = [
        task(check_precedence, executable),
        task(check_unwrap_expressions, executable),
        task(check_nested_type_groups, executable),
        task(check_arrow_after_arguments, executable),
        task(check_cli, executable),
        task(check_disambiguation, executable),
        task(check_prior_deferrals, executable),
        task(check_module_imports_and_enum_members, executable),
        task(check_enum_body_order, executable),
        task(check_revised_syntax, executable),
        task(check_ignored_modifier_positions, executable),
        task(check_compiler_identifier_positions, executable),
        task(check_foreign_argument_text, executable),
        task(check_foreign_text_in_discarded_branches, executable),
        task(check_compiler_message_types, executable),
        task(check_nesting_recovery, executable),
    ]
    if not options.probes_only:
        tasks.append(task(check_corpus, executable, options.details))
    try:
        checks.run(tasks)
        checks.finish()
    except (OSError, ValueError) as error:
        print(f"FAIL parser checks: {error}")
        return 1
    print("Parser probes passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())