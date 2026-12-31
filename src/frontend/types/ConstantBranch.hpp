#pragma once

#include <algorithm>
#include <vector>

#include "syntax/ast.hpp"

namespace AOO::Frontend {
    inline constexpr auto constantBranchHelp =
        "A branch with braces is never compile-time known. Write its value as an expression without braces.";

    template<typename KnownCondition, typename KnownMatch>
    inline std::optional<SourceRange> constantBranch(const AST& tree, ExprID id, KnownCondition knownCondition, KnownMatch knownMatch) {
        for (;;) {
            const auto& syntax = tree.exprs[id.index].syntax;
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) {
                id = group->expression;
                continue;
            }
            BodySyntax chosen;
            if (const auto* branch = std::get_if<IfExpr>(&syntax); branch && !branch->head.type) {
                const auto selected = knownCondition(branch->head.condition);
                if (!selected) {
                    const auto* first = std::get_if<StmtID>(&branch->thenBranch);
                    if (first && std::holds_alternative<StmtID>(branch->otherwise)) return tree.stmts[first->index].source;
                    return {};
                }
                chosen = *selected ? branch->thenBranch : branch->otherwise;
            } else if (const auto* match = std::get_if<MatchExpr>(&syntax)) {
                const auto selected = knownMatch(id);
                if (!selected) return {};
                chosen = match->body.arms[selected->arm].body;
            } else return {};
            if (const auto* block = std::get_if<StmtID>(&chosen)) return tree.stmts[block->index].source;
            id = std::get<ExprID>(chosen);
        }
    }

    inline bool compilerErrorIn(const std::vector<Diagnostic>& diagnostics, SourceRange range) {
        return std::ranges::any_of(diagnostics, [&](const Diagnostic& issue) {
            return issue.code == "type.compiler-error" && issue.range.file == range.file
                && range.begin <= issue.range.begin && issue.range.end <= range.end;
        });
    }

    inline Diagnostic constantBranchDiagnostic(Diagnostic diagnostic, std::optional<SourceRange> block) {
        if (block) {
            diagnostic.originalRange = diagnostic.range;
            diagnostic.range = *block;
            diagnostic.help = constantBranchHelp;
        }
        return diagnostic;
    }
} // namespace AOO::Frontend