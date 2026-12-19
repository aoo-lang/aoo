#pragma once

#include <algorithm>

#include "ast.hpp"

namespace AOO::Frontend {
    inline bool hasSourceYield(const AST& tree, StmtID body) {
        const auto contains = [](SourceRange outer, SourceRange inner) {
            return outer.begin <= inner.begin && inner.end <= outer.end;
        };
        const auto bounds = tree.stmts[body.index].source;
        return std::ranges::any_of(tree.stmts, [&](const auto& stmt) {
            if (!std::holds_alternative<YieldStmt>(stmt.syntax) || !contains(bounds, stmt.source)) return false;
            return !std::ranges::any_of(tree.exprs, [&](const auto& expr) {
                const auto* lambda = std::get_if<LambdaExpr>(&expr.syntax);
                if (!lambda || !contains(bounds, expr.source)) return false;
                const auto range = std::visit([&](auto id) {
                    if constexpr (std::is_same_v<decltype(id), StmtID>) return tree.stmts[id.index].source;
                    else return tree.exprs[id.index].source;
                }, lambda->body);
                return contains(range, stmt.source);
            });
        });
    }
} // namespace AOO::Frontend