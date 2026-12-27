"""Verify AST lowering against the CST, raw byte ranges and semantic node fields."""

from __future__ import annotations

import argparse
from collections.abc import Iterator, Mapping
from dataclasses import dataclass
from pathlib import Path
import subprocess
import tempfile
from typing import TYPE_CHECKING

from check_runner import CheckRunner, add_jobs, task
from stage_schema import is_array, is_object, records
from test_frontend import ROOT, check, diagnostics, run
from test_parser import Tree, array_field, int_field, object_fields, read_trees, string_field

if TYPE_CHECKING:
    from typing import TypeAlias


Span: TypeAlias = "tuple[int, int]"
ARENAS = {"Decl": "decls", "Stmt": "stmts", "Expr": "exprs", "Type": "types", "Pattern": "patterns"}


# The correspondence below is a test oracle independent of the lowerer.
CST_ORIGINS = {
    "Decl": {
        "ErrorDecl": {"Error", "Missing"},
        "ExportDecl": {"Export"},
        "TopLevelVisibilityDecl": {"TopLevelVisibility"},
        "ImportDecl": {"ImportDecl", "ReExport"},
        "FunctionDecl": {"FunctionDecl"},
        "OperatorDecl": {"OperatorDecl"},
        "VariableDecl": {"VariableDecl"},
        "FieldDecl": {"FieldDecl"},
        "FieldRequirementDecl": {"FieldRequirement"},
        "TypeDecl": {"TypeDecl"},
        "EnumDecl": {"EnumDecl"},
        "TraitDecl": {"TraitDecl"},
        "AliasDecl": {"TypeAlias", "TraitAlias"},
        "TraitImplementationDecl": {"TraitImpl", "InlineTraitImpl"},
        "MemberDecl": {"Member"},
        "VisibilityDecl": {"VisibilitySection"},
        "DupDecl": {"DupDecl"},
        "DestructorDecl": {"Destructor"},
    },
    "Stmt": {
        "ErrorStmt": {"Error", "Missing"},
        "BlockStmt": {"Block"},
        "ExpressionBodyStmt": {"ExpressionBody"},
        "ExpressionStmt": {"ExprStmt"},
        "ExpansionStmt": {"ExpansionStmt"},
        "DeclarationStmt": {"VariableDecl", "TypeDecl", "TypeAlias", "TraitDecl", "TraitAlias"},
        "ReturnStmt": {"ReturnStmt"},
        "YieldStmt": {"YieldStmt"},
        "BreakStmt": {"BreakStmt"},
        "ContinueStmt": {"ContinueStmt"},
        "IfStmt": {"IfStmt"},
        "ForStmt": {"ForStmt"},
        "DestructuringStmt": {"Destructuring"},
    },
    "Expr": {
        "ErrorExpr": {"Error", "Missing"},
        "NameExpr": {"NameExpression"},
        "LiteralExpr": {"LiteralExpression"},
        "GroupExpr": {"GroupedExpression"},
        "BinaryExpr": {"BinaryExpression"},
        "PrefixExpr": {"PrefixExpression"},
        "PostfixExpr": {"PostfixExpression"},
        "AssignmentExpr": {"AssignmentExpression"},
        "ComparisonExpr": {"ComparisonExpression"},
        "TraitQueryExpr": {"TraitQueryExpression"},
        "RangeExpr": {"RangeExpression"},
        "IterationExpr": {"IterationExpression"},
        "ConversionExpr": {"ConversionExpression"},
        "CallExpr": {"CallExpression"},
        "IndexExpr": {"IndexExpression", "SliceExpression"},
        "MemberExpr": {"MemberExpression"},
        "PathExpr": {"PathExpression"},
        "ConstructionExpr": {"ConstructionExpression"},
        "InitializerExpr": {"FieldInitializerList", "PositionalInitializerList"},
        "FormatExpr": {"FormatArgument"},
        "LambdaExpr": {"LambdaExpression"},
        "IfExpr": {"IfExpression"},
        "MatchExpr": {"MatchExpression"},
        "UnwrapExpr": {"UnwrapExpression"},
        "TypeOperandExpr": {"ArrayOrSliceType", "ArrayType", "BuiltinType", "ClosureType", "FunctionType",
                            "GroupedTrait", "GroupedType", "IteratorType", "MutableType", "NamedType",
                            "NullableType", "PointerType", "QualifiedType", "RangeType", "SliceType",
                            "TraitIntersection", "TraitUnion", "TypeOf"},
        "FoldExpr": {"FoldExpansion"},
    },
    "Type": {
        "ErrorType": {"Error", "Missing"},
        "NamedType": {"NamedType"},
        "BuiltinType": {"BuiltinType"},
        "GroupType": {"GroupedType", "GroupedTrait"},
        "QualifierType": {"PointerType", "NullableType", "MutableType"},
        "ArrayType": {"ArrayType", "ArrayOrSliceType"},
        "ImplementationParameterType": {"ImplementationParameterType"},
        "SliceType": {"SliceType", "ArrayOrSliceType"},
        "FunctionType": {"FunctionType"},
        "ClosureType": {"ClosureType"},
        "PathType": {"QualifiedType"},
        "TypeOf": {"TypeOf"},
        "IteratorType": {"IteratorType"},
        "RangeType": {"RangeType"},
        "TraitCombinationType": {"TraitIntersection", "TraitUnion"},
        "TraitFoldType": {"TraitFoldExpansion"},
    },
    "Pattern": {
        "ErrorPattern": {"Error", "Missing"},
        "OperandPattern": {"BinaryExpression", "CallExpression", "ComparisonExpression", "GroupedExpression",
                           "IndexExpression", "LiteralExpression", "MemberExpression", "NameExpression",
                           "PathExpression", "PrefixExpression", "RangeExpression"},
    },
}
ORIGINS = {
    (category, kind): origins
    for category, alternatives in CST_ORIGINS.items()
    for kind, origins in alternatives.items()
}


@dataclass(frozen=True)
class Reference:
    category: str
    index: int


@dataclass
class Node:
    kind: str
    origin: int
    span: Span
    errors: list[Reference]
    fields: Mapping[str, object]


@dataclass
class FileAST:
    file_id: int
    symbols: list[str]
    module: object
    declarations: list[Reference]
    compiler_statements: list[Reference]
    arenas: dict[str, list[Node]]

    def resolve(self, reference: Reference) -> Node:
        nodes = self.arenas.get(reference.category, [])
        check(0 <= reference.index < len(nodes), f"invalid AST reference {reference}")
        return nodes[reference.index]


class Options(argparse.Namespace):
    executable: Path
    jobs: int
    probes_only: bool


def read_reference(value: object) -> Reference:
    fields = object_fields(value)
    check({"category", "index"} <= fields.keys(), f"invalid AST reference fields: {fields}")
    return Reference(string_field(fields.get("category")), int_field(fields.get("index")))


def read_ast(dump: bytes) -> dict[str, FileAST]:
    files: dict[str, FileAST] = {}
    for fields in records("ast", dump):
        path = string_field(fields.get("file"))
        check(path not in files, f"{path}: duplicate AST")
        arenas: dict[str, list[Node]] = {}
        for category, key in ARENAS.items():
            arenas[category] = []
            for raw_node in array_field(fields.get(key)):
                node = object_fields(raw_node)
                arenas[category].append(Node(
                    string_field(node.get("kind")),
                    int_field(node.get("origin")),
                    (int_field(node.get("begin")), int_field(node.get("end"))),
                    [read_reference(error) for error in array_field(node.get("errors"))],
                    object_fields(node.get("fields")),
                ))
        files[path] = FileAST(
            int_field(fields.get("fileID")),
            [string_field(text) for text in array_field(fields.get("symbols"))],
            fields.get("module"),
            [read_reference(declaration) for declaration in array_field(fields.get("declarations"))],
            [read_reference(statement) for statement in array_field(fields.get("compilerStatements", []))],
            arenas,
        )
    return files


def objects_in(values: Iterator[object]) -> Iterator[Mapping[str, object]]:
    pending = list(values)
    while pending:
        value = pending.pop()
        if is_object(value):
            yield value
            pending.extend(reversed(value.values()))
        elif is_array(value):
            pending.extend(reversed(value))


def cst_spans(cst: Tree) -> list[Span | None]:
    spans: list[Span | None] = []
    for node in cst.nodes:
        if node.leaf is not None:
            spans.append(node.leaf.span)
        elif node.missing is not None:
            spans.append((node.missing, node.missing))
        else:
            children = [span for child in node.children if (span := spans[child]) is not None]
            spans.append((min(span[0] for span in children), max(span[1] for span in children))
                         if children else None)
    return spans


def validate_metadata(
    ast: FileAST, fields: Iterator[Mapping[str, object]], scope: Span, spans: list[Span | None],
    field_origin: int | None = None,
) -> Iterator[Reference]:
    for item in fields:
        if {"category", "index"} <= item.keys():
            yield Reference(string_field(item["category"]), int_field(item["index"]))
        elif isinstance(item.get("symbol"), int):
            index = int_field(item["symbol"])
            check(0 <= index < len(ast.symbols), f"unknown interned symbol {index}")
        elif {"source", "origin"} <= item.keys():
            origin = int_field(item["origin"])
            check(0 <= origin < len(spans), f"inline syntax has invalid CST origin {origin}")
            original = spans[origin]
            source = object_fields(item["source"])
            actual = (int_field(source.get("begin")), int_field(source.get("end")))
            if original is not None:
                if origin == field_origin:
                    check(original[0] <= actual[0] <= actual[1] <= original[1],
                          f"field-binding range {actual} falls outside its CST field {original}")
                else:
                    check(actual == original, f"inline syntax range {actual} does not match CST origin {original}")
        elif {"fileID", "begin", "end"} <= item.keys():
            span = (int_field(item["begin"]), int_field(item["end"]))
            check(int_field(item["fileID"]) == ast.file_id, "syntax field refers to another source file")
            check(scope[0] <= span[0] <= span[1] <= scope[1], f"field range {span} is outside parent {scope}")


def recovery_origin_matches(
    ast: FileAST, node: Node, cst: Tree, parent_kind: str | None,
) -> bool:
    origin = cst.nodes[node.origin]
    recovery = object_fields(node.fields.get("recovery"))
    if node.kind == "ErrorDecl":
        if origin.kind in {"NamedType", "FunctionType", "QualifiedType", "RangeType"} and parent_kind in {"File", "Member"}:
            # A failed declaration can leave a complete type in the file or member.
            references = (read_reference(item) for item in array_field(recovery.get("children")))
            return any(reference.category == "Type" and ast.resolve(reference).origin == node.origin
                       for reference in references)
        if origin.kind == "ModuleDecl":
            if parent_kind in {"Export", "TopLevelBlock"}:
                return True
            first = cst.nodes[cst.root].children[0]
            return parent_kind == "File" and node.origin != first
        return origin.kind == "ComptimeParameter" and parent_kind == "TraitImpl"
    if node.kind == "ErrorExpr":
        return (origin.kind == "Interpolation" and recovery.get("missing") is True
                and all(cst.nodes[child].kind == "Token" for child in origin.children))
    if node.kind == "ErrorType":
        return (origin.kind == "TraitImpl" and recovery.get("missing") is True
                and any(cst.nodes[child].kind == "ComptimeParameter" for child in origin.children))
    return False


def validate_file(
    path: str, source: bytes, ast: FileAST, cst: Tree, error_lines: set[int],
) -> None:
    spans = cst_spans(cst)
    parents = {child: node.kind for node in cst.nodes for child in node.children}
    check(len(ast.symbols) == len(set(ast.symbols)), f"{path}: duplicate interned spelling")
    seen_top: set[Reference] = set()
    first = 0
    for declaration in ast.declarations:
        check(declaration.category == "Decl" and declaration not in seen_top, f"{path}: invalid top-level declaration")
        seen_top.add(declaration)
        node = ast.resolve(declaration)
        check(first <= node.span[0], f"{path}: top-level declarations reordered")
        first = node.span[0]
    roots = [*ast.declarations, *ast.compiler_statements, *validate_metadata(ast, objects_in(iter([ast.module])), (0, len(source)), spans)]
    children: dict[Reference, list[Reference]] = {}
    preserved_errors: set[int] = set()
    preserved_holes: set[int] = set()

    def records(fields: Mapping[str, object]) -> Iterator[Mapping[str, object]]:
        yield fields
        yield from objects_in(iter(fields.values()))

    for category, nodes in ast.arenas.items():
        for index, node in enumerate(nodes):
            context = f"{path}: {category} {node.kind}, origin {node.origin}"
            check(0 <= node.origin < len(cst.nodes), f"{context}: invalid CST origin ID")
            origin = cst.nodes[node.origin]
            expected = ORIGINS.get((category, node.kind))
            lo, hi = node.span
            check(0 <= lo <= hi <= len(source), f"{context}: invalid byte range {node.span}")
            matches = expected is not None and origin.kind in expected
            if not matches and node.kind == "TopLevelVisibilityDecl" and node.fields.get("visibility") is None:
                child = ast.resolve(read_reference(node.fields["declaration"]))
                matches = child.origin == node.origin and interned(ast, node.fields.get("effectiveVisibility")) in {"public", "private"}
            if not matches and node.kind.startswith("Error"):
                first_line = source.count(b"\n", 0, lo) + 1
                last_line = first_line + source.count(b"\n", lo, hi)
                diagnosed = any(line in error_lines for line in range(first_line, last_line + 1))
                matches = diagnosed and recovery_origin_matches(ast, node, cst, parents.get(node.origin))
            check(matches, f"{context}: incorrect origin {origin.kind}, expected {expected}")
            origin_span = spans[node.origin]
            if origin_span is not None:
                check(node.span == origin_span,
                      f"{context}: byte range {node.span} does not match CST origin {origin_span}")
            if node.kind.startswith("Error"):
                preserved_errors.add(node.origin)
            if not error_lines:
                check(not node.kind.startswith("Error") and not node.errors, f"{context}: error node for clean syntax")

            fields = list(records(node.fields))
            for record in fields:
                if (marker := record.get("hole")) is not None:
                    at = object_fields(object_fields(marker).get("at"))
                    hole_origin = int_field(at.get("origin"))
                    check(0 <= hole_origin < len(cst.nodes) and cst.nodes[hole_origin].kind == "Hole",
                          f"{context}: hole marker has invalid origin {hole_origin}")
                    preserved_holes.add(hole_origin)

            field_origin = node.origin if node.kind == "FieldDecl" and origin.kind == "FieldDecl" else None
            references = [*validate_metadata(ast, iter(fields), node.span, spans, field_origin), *node.errors]
            children[Reference(category, index)] = references
            for reference in references:
                child = ast.resolve(reference)
                check(lo <= child.span[0] <= child.span[1] <= hi,
                      f"{context}: child {reference} range {child.span} falls outside parent {node.span}")
            for error in node.errors:
                check(ast.resolve(error).kind.startswith("Error"), f"{context}: non-error attached as recovery")

    reachable: set[Reference] = set()
    pending = roots.copy()
    while pending:
        reference = pending.pop()
        if reference not in reachable:
            ast.resolve(reference)
            reachable.add(reference)
            pending.extend(children[reference])
    orphans = children.keys() - reachable
    check(not orphans, f"{path}: orphan AST nodes: {sorted((ref.category, ref.index) for ref in orphans)}")
    inactive: set[int] = set()
    pending_cst = [index for index, node in enumerate(cst.nodes) if node.kind == "DiscardedBlock"]
    while pending_cst:
        index = pending_cst.pop()
        if index not in inactive:
            inactive.add(index)
            pending_cst.extend(cst.nodes[index].children)
    discarded_errors = {index for index, node in enumerate(cst.nodes) if node.kind in {"Error", "Missing"}} - preserved_errors - inactive
    check(not discarded_errors, f"{path}: AST lost CST recovery origins {sorted(discarded_errors)}")
    discarded_holes = {index for index, node in enumerate(cst.nodes) if node.kind == "Hole"} - preserved_holes - inactive
    check(not discarded_holes, f"{path}: AST lost CST hole origins {sorted(discarded_holes)}")


def stages(executable: Path, *inputs: str | Path) -> tuple[dict[str, FileAST], dict[str, Tree], dict[str, set[int]]]:
    cst = run(executable, "--emit", "cst", *inputs)
    cst_errors = diagnostics(cst)
    ast = run(executable, "--emit", "ast", *inputs)
    ast_errors = diagnostics(ast)
    check(ast.stderr == cst.stderr and ast_errors == cst_errors, "lowering changed lexical or syntax diagnostics")
    files = read_ast(ast.stdout)
    trees = read_trees(cst.stdout)
    check(list(files) == list(trees), "AST file order differs from CST file order")
    check([file.file_id for file in files.values()] == list(range(len(files))), "AST file identifiers are inconsistent")
    error_lines: dict[str, set[int]] = {}
    for path, first, _, last, _, _ in cst_errors:
        error_lines.setdefault(path, set()).update(range(first, last + 1))
    return files, trees, error_lines


def literal(executable: Path, source: str) -> FileAST:
    files, csts, errors = stages(executable, "--literal-code", source)
    path = "<literal-code>"
    file = files[path]
    validate_file(path, source.encode(), file, csts[path], errors.get(path, set()))
    return file


def only(ast: FileAST, category: str, kind: str) -> Node:
    nodes = [node for node in ast.arenas[category] if node.kind == kind]
    check(len(nodes) == 1, f"expected one {category} {kind}, found {len(nodes)}")
    return nodes[0]


def resolve_as(ast: FileAST, value: object, category: str, kind: str) -> Node:
    reference = read_reference(value)
    node = ast.resolve(reference)
    check(reference.category == category and node.kind == kind,
          f"expected {category} {kind}, got {reference.category} {node.kind}")
    return node


def interned(ast: FileAST, value: object) -> str:
    index = int_field(object_fields(value).get("symbol"))
    check(0 <= index < len(ast.symbols), f"invalid symbol reference {index}")
    return ast.symbols[index]


def name(ast: FileAST, value: object) -> str:
    return interned(ast, object_fields(value).get("symbol"))


def items(record: object, key: str = "items") -> list[Mapping[str, object]]:
    return [object_fields(value) for value in array_field(object_fields(record).get(key))]


def check_declarations(executable: Path) -> None:
    ast = literal(executable, """
        module ping:pong;
        import module pkg:sub as alias;
        import module pkg:*;
        export i32 main(i32 number := 2) { return number + 0x2 * 3; }
    """)
    segments = array_field(object_fields(ast.module).get("segments"))
    check([name(ast, segment) for segment in segments] == ["ping", "pong"], "wrong module path")
    top = [ast.resolve(reference) for reference in ast.declarations]
    check([node.kind for node in top] == ["ImportDecl", "ImportDecl", "ExportDecl"], "wrong top-level order")
    alias, wildcard, export = top
    alias_branch = object_fields(object_fields(alias.fields.get("tail")).get("syntax"))
    check(alias.fields.get("module") is True and name(ast, alias_branch.get("alias")) == "alias",
          "module import lost the module marker or alias")
    root = array_field(alias.fields.get("root"))
    check([name(ast, segment) for segment in [*root, *array_field(alias_branch.get("path"))]] == ["pkg", "sub"],
          "import path was not preserved")
    tail = object_fields(wildcard.fields.get("tail"))
    check("recursive" not in object_fields(tail.get("syntax")), "wildcard retained a recursive field")
    function = resolve_as(ast, export.fields.get("declaration"), "Decl", "FunctionDecl")
    check(name(ast, function.fields.get("name")) == "main", "function name missing")
    parameter = items(function.fields.get("parameters"))[0]
    result_type = resolve_as(ast, function.fields.get("result"), "Type", "NamedType")
    check(name(ast, result_type.fields.get("name")) == "i32", "primitive type name missing")
    default = resolve_as(ast, array_field(parameter.get("defaults"))[0], "Expr", "LiteralExpr")
    check(interned(ast, default.fields.get("spelling")) == "2", "parameter default missing")
    check(default.fields.get("tokenKind") == "Integer", "literal token kind erased")
    block = resolve_as(ast, function.fields.get("body"), "Stmt", "BlockStmt")
    returned = resolve_as(ast, array_field(block.fields.get("statements"))[0], "Stmt", "ReturnStmt")
    check(block.span[0] <= returned.span[0] < returned.span[1] <= block.span[1], "return misplaced")
    add = resolve_as(ast, returned.fields.get("value"), "Expr", "BinaryExpr")
    check(interned(ast, add.fields.get("operation")) == "+", "binary addition operator missing")
    left = resolve_as(ast, add.fields.get("left"), "Expr", "NameExpr")
    use_symbol = object_fields(object_fields(left.fields.get("name")).get("symbol"))
    declaration_symbol = object_fields(object_fields(parameter.get("name")).get("symbol"))
    check(int_field(use_symbol.get("symbol")) == int_field(declaration_symbol.get("symbol")),
          "declaration and use of one name have different symbols")
    multiply = resolve_as(ast, add.fields.get("right"), "Expr", "BinaryExpr")
    integer = resolve_as(ast, multiply.fields.get("left"), "Expr", "LiteralExpr")
    check(interned(ast, multiply.fields.get("operation")) == "*"
          and interned(ast, integer.fields.get("spelling")) == "0x2", "precedence or scalar spelling changed")


    sections = literal(executable, """
        module test;
        public:
        type Point {}
        private i32 hidden() => 0;
        export module:Point as Position;
        export module:Point value = {};
        private:
        i32 final() => 1;
    """)
    items_ = [sections.resolve(declaration) for declaration in sections.declarations]
    check([item.kind for item in items_] == [
          "VisibilityDecl", "TopLevelVisibilityDecl", "TopLevelVisibilityDecl", "ExportDecl",
          "ExportDecl", "VisibilityDecl", "TopLevelVisibilityDecl"], "incorrect top-level forms")
    for index, written, effective in ((1, None, "public"), (2, "private", "private"), (6, None, "private")):
        fields = items_[index].fields
        check((interned(sections, fields["visibility"]) if fields["visibility"] else None) == written
              and interned(sections, fields["effectiveVisibility"]) == effective, "visibility was not preserved")
    own = resolve_as(sections, items_[3].fields["declaration"], "Decl", "ImportDecl")
    value = resolve_as(sections, items_[4].fields["declaration"], "Decl", "VariableDecl")
    check(own.fields["ownExport"] is True and bool(value.fields["declarators"]), "module path confused with a declaration")


def check_expression_forms(executable: Path) -> None:
    ast = literal(executable, """
        void probe() {
            auto closure = [port] i32 () => port;
            auto value = Config {port};
            emit(f"port={port}");
            auto selected = lookup() else return;
        }
    """)
    capture = items(only(ast, "Expr", "LambdaExpr").fields.get("captures"))[0]
    check(name(ast, capture.get("name")) == "port" and capture.get("type") is None
          and capture.get("initializer") is None, "capture shorthand was rewritten")
    initializer = only(ast, "Expr", "InitializerExpr")
    field = array_field(initializer.fields.get("items"))[0]
    check(name(ast, object_fields(field).get("field")) == "port" and object_fields(field).get("value") is None,
          "field shorthand was rewritten")
    formatted = only(ast, "Expr", "FormatExpr")
    pieces = [object_fields(piece) for piece in array_field(formatted.fields.get("pieces"))]
    check(interned(ast, formatted.fields.get("opening")) == 'f"'
          and len(pieces) == 3 and interned(ast, pieces[0].get("spelling")) == "port="
          and interned(ast, pieces[2].get("spelling")) == "", "format text/interpolation order lost")
    resolve_as(ast, pieces[1].get("expression"), "Expr", "NameExpr")
    unwrap = only(ast, "Expr", "UnwrapExpr")
    resolve_as(ast, unwrap.fields.get("operand"), "Expr", "CallExpr")
    check(interned(ast, object_fields(unwrap.fields.get("handler")).get("action")) == "return",
          "unwrap action was dropped")


def check_type_or_value(executable: Path) -> None:
    ast = literal(executable, """
        bool equal = Box<T> == (other);
        void use() { choose<u8~>void, Type:Item, Name<T>, array[0], func(arg), (name)>(); }
    """)
    comparison = only(ast, "Expr", "ComparisonExpr")
    resolve_as(ast, comparison.fields.get("left"), "Expr", "NameExpr")
    resolve_as(ast, comparison.fields.get("right"), "Expr", "GroupExpr")
    choose = next(node for node in ast.arenas["Expr"] if node.kind == "NameExpr"
                  and name(ast, node.fields.get("name")) == "choose")
    arguments = items(choose.fields.get("arguments"))
    expected = [("Type", "IteratorType"), ("Expr", "PathExpr"), ("Expr", "NameExpr"),
                ("Expr", "IndexExpr"), ("Expr", "CallExpr"), ("Expr", "GroupExpr")]
    check(len(arguments) == len(expected), "compile-time argument count changed")
    for argument, (category, kind) in zip(arguments, expected):
        resolve_as(ast, argument.get("value"), category, kind)

    paths = literal(executable, """
        type FromCall = make(1):x:Type;
        type FromMember = r.p:x:Type;
        type FromIndex = a[0]:x:Type;
        type FromCallable = P(u8):type:ReturnType;
        type Callable = P(u8);
    """)
    aliases = {name(paths, node.fields.get("name")): node.fields.get("target")
               for node in paths.arenas["Decl"] if node.kind == "AliasDecl"}
    for alias, kind in (("FromCall", "CallExpr"), ("FromMember", "MemberExpr"), ("FromIndex", "IndexExpr"),
                        ("FromCallable", "CallExpr")):
        result = resolve_as(paths, aliases[alias], "Type", "PathType")
        handle = resolve_as(paths, result.fields.get("base"), "Type", "PathType")
        resolve_as(paths, handle.fields.get("base"), "Expr", kind)
    resolve_as(paths, aliases["Callable"], "Type", "FunctionType")


def check_scope_shapes(executable: Path) -> None:
    ast = literal(executable, """
        void scopes() {
            auto local = 'x';
            'outer: for {
                { auto nested = r"line\u2028separator"; break 'outer; }
            }
        }
    """)
    loop = only(ast, "Stmt", "ForStmt")
    jump = only(ast, "Stmt", "BreakStmt")
    first_label = name(ast, loop.fields.get("label"))
    check(first_label.lstrip("'") == "outer" and first_label == name(ast, jump.fields.get("label")),
          "label declaration and jump spelling differ")
    body = resolve_as(ast, loop.fields.get("body"), "Stmt", "BlockStmt")
    inner = resolve_as(ast, array_field(body.fields.get("statements"))[0], "Stmt", "BlockStmt")
    children = array_field(inner.fields.get("statements"))
    check(len(children) == 2, "nested scope did not keep its declaration and jump")
    resolve_as(ast, children[0], "Stmt", "DeclarationStmt")
    resolve_as(ast, children[1], "Stmt", "BreakStmt")
    scalars = {string_field(node.fields.get("tokenKind")): interned(ast, node.fields.get("spelling"))
               for node in ast.arenas["Expr"] if node.kind == "LiteralExpr"}
    check(scalars == {"Character": "'x'", "String": 'r"line\u2028separator"'}, "scalar spelling not preserved")


def check_destructuring_and_ranges(executable: Path) -> None:
    source = "void f() { auto [void, middle, void] = a; x[..]; x[i..]; x[..=j]; }"
    ast = literal(executable, source)
    bindings = array_field(only(ast, "Stmt", "DestructuringStmt").fields.get("bindings"))
    check(len(bindings) == 3 and name(ast, bindings[1]) == "middle", "destructuring binding changed position")
    for slot, offset in ((0, source.index("[void") + 1), (2, source.index("void]"))):
        skip = object_fields(bindings[slot])
        span = object_fields(object_fields(skip.get("at")).get("source"))
        check("symbol" not in skip and (span.get("begin"), span.get("end")) == (offset, offset + 4),
              "a skipped binding lost its source or declared a name")
    named = literal(executable, "void f() { auto! {o = owner, count} = account; }")
    unpack = only(named, "Stmt", "DestructuringStmt").fields
    alias, plain = array_field(unpack.get("bindings"))
    fields = object_fields(alias)
    check(unpack.get("mutableBindings") is True and unpack.get("positional") is False
          and name(named, fields.get("name")) == "o" and name(named, fields.get("field")) == "owner"
          and name(named, plain) == "count", "named destructuring lost the local or the source field")
    ranges = [node.fields for node in ast.arenas["Expr"] if node.kind == "RangeExpr"]
    check([(r.get("first") is not None, r.get("last") is not None, r.get("inclusive")) for r in ranges]
          == [(False, False, False), (True, False, False), (False, True, True)], "slice bounds lost")
    for decl, missing, present in (("type R = ..T;", "first", "last"), ("type R = T..;", "last", "first")):
        recovered = literal(executable, decl)
        fields = only(recovered, "Type", "RangeType").fields
        resolve_as(recovered, fields.get(missing), "Type", "ErrorType")
        resolve_as(recovered, fields.get(present), "Type", "NamedType")


def check_cli(executable: Path) -> None:
    empty = literal(executable, "// leading and trailing trivia only")
    check(not empty.declarations and empty.module is None and not any(empty.arenas.values()),
          "trivia-only input produced semantic nodes")
    hole = literal(executable, "void todo() {...}")
    block = only(hole, "Stmt", "BlockStmt")
    check(block.fields.get("hole") is not None
          and all(not node.kind.startswith("Error") for nodes in hole.arenas.values() for node in nodes),
          "valid body hole became an error node")
    source = "void broken() { return (1 + ); }\ni32 good() => 7;"
    ast = literal(executable, source)
    check(any(node.kind.startswith("Error") for nodes in ast.arenas.values() for node in nodes),
          "malformed input has no explicit error node")
    siblings = [ast.resolve(reference) for reference in ast.declarations]
    check(len(siblings) == 2 and name(ast, siblings[-1].fields.get("name")) == "good",
          "syntax recovery lost the next declaration")
    normal = run(executable, "--literal-code", source)
    token = run(executable, "--emit", "token", "--literal-code", source)
    cst = run(executable, "--emit", "cst", "--literal-code", source)
    check(not normal.stdout and normal.stderr == cst.stderr and diagnostics(normal),
          "normal CLI stopped before inspecting syntax")
    check(not diagnostics(token) and token.stdout and cst.stdout, "lexical mode ran syntax or dump missing")
    normal = run(executable, "--emit", "ast", "--literal-code", "i32 main() => 0;")
    check(normal.returncode == 0 and bool(records("ast", normal.stdout)) and not normal.stderr, "normal clean compile failed")

    with tempfile.TemporaryDirectory(dir=executable.parent) as temporary:
        folder = Path(temporary)
        first = folder / "坏.aoo"
        second = folder / "other.aoo"
        destination = folder / "ast.jsonl"
        first.write_bytes(b"module alpha; i32 onlyFirst = \xff;")
        second.write_bytes(b"module beta; i32 onlySecond = 5;")
        files, trees, errors = stages(executable, first, second)
        names = [str(first), str(second)]
        check(list(files) == names and set(errors) == {names[0]}, "multifile AST mixed diagnostics")
        for path in (first, second):
            validate_file(str(path), path.read_bytes(), files[str(path)], trees[str(path)], errors.get(str(path), set()))
        check("onlyFirst" not in files[names[1]].symbols and "alpha" not in files[names[1]].symbols
              and "onlySecond" not in files[names[0]].symbols, "files share unrelated symbols")
        direct = run(executable, "--emit", "ast", first, second)
        redirected = run(executable, "--emit", f"ast={destination}", first, second)
        check(records("ast", destination.read_bytes()) == records("ast", direct.stdout), "redirected AST records differ")
        check(redirected.returncode == direct.returncode and redirected.stderr == direct.stderr and not redirected.stdout
              and destination.read_bytes().splitlines() == direct.stdout.splitlines(),
              "AST dump-to differs from stdout")
        original = second.read_bytes()
        alias = run(executable, "--emit", f"ast={second}", second)
        check(alias.returncode == 1 and not alias.stdout and second.read_bytes() == original,
              "dump-to AST can overwrite its own input")


def check_corpus(executable: Path) -> None:
    paths = sorted(ROOT.glob("tests/**/*.aoo"))
    check(bool(paths), "design inputs are missing")
    files, csts, errors = stages(executable, *paths)
    check(list(files) == [str(path) for path in paths], "AST corpus output missing input files")
    for path in paths:
        name = str(path)
        validate_file(name, path.read_bytes(), files[name], csts[name], errors.get(name, set()))
    print(f"Verified AST origins and ranges against CSTs of {len(paths)} design and example files")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path, help="Path to the built aoo executable.")
    add_jobs(parser)
    parser.add_argument("--probes-only", action="store_true", help="Only run the focused AST and CLI probes.")
    options = parser.parse_args(namespace=Options())
    executable = options.executable.resolve()
    if not executable.is_file():
        parser.error(f"executable not found: {executable}")
    checks = CheckRunner(options.jobs)
    tasks = [
        task(check_declarations, executable),
        task(check_expression_forms, executable),
        task(check_type_or_value, executable),
        task(check_scope_shapes, executable),
        task(check_destructuring_and_ranges, executable),
        task(check_cli, executable),
    ]
    if not options.probes_only:
        tasks.append(task(check_corpus, executable))
    try:
        checks.run(tasks)
        checks.finish()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"FAIL AST checks: {error}")
        return 1
    print("AST probes passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())