#pragma once

#include <map>
#include <numeric>
#include <span>

#include "mir/analysis.hpp"
#include "mir/lowering.hpp"
#include "mir/RedundantDups.hpp"
#include "resolve/ModuleResolver.hpp"
#include "resolve/NameResolver.hpp"
#include "source.hpp"
#include "syntax/ASTLowerer.hpp"
#include "syntax/Parser.hpp"
#include "syntax/ast.hpp"
#include "syntax/cst.hpp"
#include "syntax/lexer.hpp"
#include "types/TypeChecker.hpp"

namespace AOO::Frontend {
    [[nodiscard]] inline LexResult lex(const SourceFile& source) {
        return detail::Scanner(source).scan();
    }
    [[nodiscard]] inline ParseResult parse(const SourceFile& source, const LexResult& lexed) {
        return detail::Parser(source, lexed).parseFile();
    }

    // Report relaxed lexical diagnostics at the same stage as guarded syntax diagnostics.
    [[nodiscard]] inline ParseResult parse(const SourceFile& source, LexResult& lexed) {
        auto parsed = parse(source, std::as_const(lexed));
        if (lexed.diagnostics.empty()) return parsed;
        auto blocks = std::move(parsed.relaxedLexicalBlocks);
        if (blocks.empty()) return parsed;
        std::ranges::sort(blocks, [](const auto& left, const auto& right) {
            const auto& a = left.range;
            const auto& b = right.range;
            return a.begin == b.begin ? a.end > b.end : a.begin < b.begin;
        });
        std::vector<std::size_t> order(lexed.diagnostics.size());
        std::iota(order.begin(), order.end(), std::size_t{});
        std::ranges::stable_sort(order, {}, [&](auto index) { return lexed.diagnostics[index].range.begin; });
        std::vector<const RelaxedLexicalBlock*> active;
        auto next = blocks.begin();
        for (const auto index : order) {
            auto& diagnostic = lexed.diagnostics[index];
            if (!diagnostic.code.starts_with("lex.") || diagnostic.code.starts_with("lex.unterminated-")
                || diagnostic.code == "lex.invalid-utf8" || diagnostic.code == "lex.misplaced-bom"
                || diagnostic.code == "lex.literal-line-break") continue;
            const auto at = diagnostic.range;
            while (next != blocks.end() && next->range.begin <= at.begin) {
                const auto* block = &*next++;
                while (!active.empty() && active.back()->range.end <= block->range.begin)
                    active.pop_back();
                active.push_back(block);
            }
            while (!active.empty() && active.back()->range.end <= at.begin) active.pop_back();
            const auto block = std::find_if(active.rbegin(), active.rend(), [&](const auto* item) {
                return at.end <= item->range.end;
            });
            if (block == active.rend()) continue;
            const auto branch = (*block)->runtimeBody ? std::optional{(*block)->range} : std::nullopt;
            parsed.guardedDiagnostics.push_back({std::move(diagnostic), branch});
            diagnostic.code.clear();
        }
        std::erase_if(lexed.diagnostics, [](const auto& diagnostic) { return diagnostic.code.empty(); });
        return parsed;
    }
    [[nodiscard]] inline AST lowerAST(const SourceFile& source, const LexResult& lexed, const ParseResult& parsed, Interner& interner) {
        return detail::ASTLowerer(source, lexed, parsed, interner).lower();
    }
    [[nodiscard]] inline ModuleGraph resolveModules(std::span<const ProgramFile> inputs, const Interner& interner, const CImports* headers = &CImports::empty()) {
        return ModuleResolver(inputs, interner, headers).resolve();
    }
    [[nodiscard]] inline FileNames resolveNames(const ProgramFile& file, const NameIndex& index, const Interner& interner,
        bool recordAliasScopes = false, bool recordBindings = false, std::optional<std::size_t> cursor = {}) {
        return NameResolver(file, index, interner, recordAliasScopes, recordBindings, cursor).resolve();
    }
    [[nodiscard]] inline ProgramTypes checkTypes(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner,
        std::size_t depth = InstantiationLimits::defaultDepth, GenericDefinitions* definitions = nullptr,
        llvm::function_ref<void()> checkpoint = {}, bool editorActions = false, const CursorBody* cursor = nullptr, bool memoryLayouts = false
    ) {
        return TypeChecker(index, names, interner, depth, checkpoint).check(definitions, editorActions, cursor, memoryLayouts);
    }
    [[nodiscard]] inline MIR::Program lowerMIR(
        const NameIndex& index,
        const std::map<FileID, FileNames>& names,
        const Interner& interner,
        const ProgramTypes& types,
        MIR::Options options = {},
        llvm::function_ref<void()> checkpoint = {}
    ) {
        auto program = MIR::lower(index, names, interner, types, options, {}, checkpoint);
        MIR::analyze(program, types, index, interner, checkpoint);
        GenericBodyChecks::publish(types.definitionWrites, program.diagnostics);
        return program;
    }
    struct CompilationTarget {
        std::string_view triple;
        const std::set<std::string, std::less<>>& flags;
        const std::map<std::string, std::string, std::less<>>& options;

        // Keep the same variant, layout and reflection machinery as ordinary
        // enums. The module has a symbol that no program can declare or import.
        inline std::string declarations() const {
            const bool windows = triple.contains("windows");
            return std::string("module target; export enum Arch { X86_64, Aarch64 } "
                "export enum Os { Windows, Linux } export enum CLibrary { Ucrt, Glibc } "
                "export Arch arch = ") + (triple.starts_with("aarch64") ? "Aarch64" : "X86_64")
                + "; export Os os = " + (windows ? "Windows" : "Linux")
                + "; export CLibrary c_library = " + (windows ? "Ucrt" : "Glibc") + ";";
        }

        inline ProgramFile module(const SourceFile& source, Interner& names) const {
            const auto tokens = lex(source);
            auto ast = lowerAST(source, tokens, parse(source, tokens), names);
            ast.module->segments.front().symbol = names.intern("#target");
            return {std::move(ast), {}, source.path(), &flags, &options, true};
        }

        static inline bool usesTarget(const SourceFile& source, const LexResult& tokens, const ParseResult& tree) {
            if (!source.bytes().contains("#target")) return false;
            const auto visit = [&](auto&& self, NodeID id) -> bool {
                const auto& node = tree.nodes[id];
                if (node.kind == CSTKind::IgnoredCompilerModifier || node.kind == CSTKind::DiscardedBlock) return false;
                if (node.leaf) {
                    const auto& token = tokens.tokens[node.leaf->token];
                    return token.kind == TokenKind::CompilerIdentifier
                        && source.bytes().substr(token.range.begin, token.range.end - token.range.begin) == "#target";
                }
                return std::ranges::any_of(node.children, [&](NodeID child) {
                    return (node.kind != CSTKind::TopLevelIf || tree.nodes[child].kind != CSTKind::IfHead) && self(self, child);
                });
            };
            return visit(visit, tree.root);
        }

        static inline bool conditionSyntax(const AST& ast, const Interner& names, TypeOrExpr item, bool bareVariant = false) {
            if (const auto* type = std::get_if<TypeID>(&item)) {
                const auto& syntax = ast.types[type->index].syntax;
                if (const auto* root = std::get_if<NamedType>(&syntax))
                    return root->name && names.text(root->name->symbol) == "#target" && !root->arguments;
                if (const auto* path = std::get_if<PathType>(&syntax))
                    return path->segment.name && !path->segment.arguments && conditionSyntax(ast, names, path->base);
                return false;
            }
            const auto& syntax = ast.exprs[std::get<ExprID>(item).index].syntax;
            const auto allowed = [&](TypeOrExpr operand, bool variant = false) { return conditionSyntax(ast, names, operand, variant); };
            if (const auto* name = std::get_if<NameExpr>(&syntax)) {
                if (!name->name || name->arguments || name->cRoot) return false;
                const auto word = names.text(name->name->symbol);
                return name->compiler || word == "true" || word == "false"
                    || (bareVariant && word != "module" && !detail::isPrimitiveTypeName(word));
            }
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) return names.text(literal->spelling) != "self";
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) return allowed(group->expression, bareVariant);
            if (const auto* unary = std::get_if<PrefixExpr>(&syntax)) return allowed(unary->operand);
            if (const auto* unary = std::get_if<PostfixExpr>(&syntax)) return allowed(unary->operand);
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) return allowed(binary->left) && allowed(binary->right);
            if (const auto* comparison = std::get_if<ComparisonExpr>(&syntax)) return allowed(comparison->left, true) && allowed(comparison->right, true);
            if (const auto* path = std::get_if<PathExpr>(&syntax))
                return path->segment.name && !path->segment.arguments && allowed(path->base);
            if (const auto* call = std::get_if<CallExpr>(&syntax))
                return allowed(call->callee) && std::ranges::all_of(call->arguments.items, [&](const auto& arg) {
                    return !arg.name && !arg.expansion && arg.value && allowed(*arg.value);
                });
            return false;
        }

        inline void select(const SourceFile& source, const LexResult& tokens, ParseResult& tree) const {
            SourceRangeIndex discarded;
            const auto boundary = [&](auto&& self, NodeID id, bool end) -> std::optional<std::size_t> {
                const auto& node = tree.nodes[id];
                if (node.leaf) return end ? node.leaf->range.end : node.leaf->range.begin;
                for (std::size_t i = 0; i < node.children.size(); ++i)
                    if (auto at = self(self, node.children[end ? node.children.size() - i - 1 : i], end)) return at;
                return {};
            };
            const auto choose = [&](NodeID head) -> std::optional<bool> {
                Interner names;
                auto ast = detail::ASTLowerer(source, tokens, tree, names).isolatedCondition(head);
                const auto site = ast.decls.front().source;
                const auto expression = std::get<VariableDecl>(ast.decls.front().syntax).declarators.front().initializer;
                if (conditionSyntax(ast, names, expression)) {
                    const SourceFile target{source.id() + 1, "<#target>", declarations()};
                    const ProgramFile units[] = {{std::move(ast), {}, source.path(), &flags, &options}, module(target, names)};
                    const auto graph = resolveModules(units, names);
                    const NameIndex index(graph, units, CImports::empty());
                    std::map<FileID, FileNames> resolved;
                    for (const auto& input : units) resolved.emplace(input.ast.file, resolveNames(input, index, names));
                    const auto types = checkTypes(index, resolved, names);
                    const auto it = types.globalConstants.find({source.id(), 0, 0});
                    if (it != types.globalConstants.end() && resolved.at(source.id()).diagnostics.empty()
                        && std::ranges::none_of(types.diagnostics, [](const auto& d) { return d.severity == DiagnosticSeverity::Error; })) {
                        if (const auto value = types.table[it->second].bits) return *value != 0;
                    }
                }
                tree.diagnostics.push_back({"parse.top-level-condition",
                    "A top-level condition must be a compile-time bool independent of declarations in the file.", site});
                return {};
            };
            const auto visit = [&](auto&& self, NodeID parent) -> void {
                auto& node = tree.nodes[parent];
                std::optional<bool> branch;
                bool conditional = false;
                for (auto child : node.children) {
                    auto& kind = tree.nodes[child].kind;
                    if (kind == CSTKind::IfHead) {
                        conditional = true;
                        branch = choose(child);
                    }
                    else if (kind == CSTKind::TopLevelBlock || kind == CSTKind::TopLevelIf) {
                        if (conditional && !branch.value_or(false)) {
                            kind = CSTKind::DiscardedBlock;
                            const auto begin = boundary(boundary, child, false);
                            const auto end = boundary(boundary, child, true);
                            if (begin && end) discarded.append(*begin, *end);
                        } else self(self, child);
                        if (branch) *branch = !*branch;
                    }
                }
            };
            visit(visit, tree.root);
            std::erase_if(tree.guardedDiagnostics, [&](const auto& item) { return discarded.contains(item.diagnostic.range); });
        }
    };
} // namespace AOO::Frontend