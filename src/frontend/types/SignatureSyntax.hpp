#pragma once

#include "syntax/ast.hpp"

namespace AOO::Frontend {
    struct CallableTypeHole {
        SourceRange source;
        bool returns;
    };

    // Check only the written type constructors. A length or a compile-time
    // argument may use auto as a placeholder without making the type inferred.
    inline std::optional<CallableTypeHole> callableTypeHole(const AST& ast, TypeOrExpr id, const Interner& names, bool returns) {
        const auto nested = [&](TypeOrExpr part, bool output) { return callableTypeHole(ast, part, names, output); };
        if (const auto* type = std::get_if<TypeID>(&id)) {
            const auto& node = ast.types[type->index];
            const auto& syntax = node.syntax;
            if (const auto* builtin = std::get_if<BuiltinType>(&syntax); builtin && names.text(builtin->spelling) == "auto")
                return CallableTypeHole{node.source, returns};
            if (const auto* group = std::get_if<GroupType>(&syntax)) return nested(group->type, returns);
            if (const auto* qual = std::get_if<QualifierType>(&syntax)) return nested(qual->type, returns);
            if (const auto* slice = std::get_if<SliceType>(&syntax)) return nested(slice->element, returns);
            if (const auto* array = std::get_if<ArrayType>(&syntax)) return nested(array->element, returns);
            const auto callable = [&](TypeID result, const Parameters& params) -> std::optional<CallableTypeHole> {
                if (auto hole = nested(result, true)) return hole;
                for (const auto& param : params.items)
                    if (param.type) if (auto hole = nested(*param.type, false)) return hole;
                return {};
            };
            if (const auto* fn = std::get_if<FunctionType>(&syntax)) return callable(fn->result, fn->parameters);
            if (const auto* fn = std::get_if<ClosureType>(&syntax)) {
                if (auto hole = callable(fn->result, fn->parameters)) return hole;
                for (auto capture : fn->captures)
                    if (auto hole = nested(capture, false)) return hole;
            }
            if (const auto* iterator = std::get_if<IteratorType>(&syntax)) {
                if (auto hole = nested(iterator->yielded, returns)) return hole;
                return nested(iterator->returned, returns);
            }
            return {};
        }
        const auto& node = ast.exprs[std::get<ExprID>(id).index];
        if (const auto* name = std::get_if<NameExpr>(&node.syntax);
            name && name->name && names.text(name->name->symbol) == "auto") return CallableTypeHole{node.source, returns};
        if (const auto* type = std::get_if<TypeOperandExpr>(&node.syntax)) return nested(type->type, returns);
        if (const auto* group = std::get_if<GroupExpr>(&node.syntax)) return nested(group->expression, returns);
        if (const auto* index = std::get_if<IndexExpr>(&node.syntax); index && !index->slice) return nested(index->operand, returns);
        if (const auto* post = std::get_if<PostfixExpr>(&node.syntax)) return nested(post->operand, returns);
        if (const auto* pre = std::get_if<PrefixExpr>(&node.syntax); pre && names.text(pre->operation) == "~") return nested(pre->operand, returns);
        if (const auto* call = std::get_if<CallExpr>(&node.syntax)) {
            if (auto hole = nested(call->callee, true)) return hole;
            for (const auto& arg : call->arguments.items)
                if (arg.value && !arg.expansion) if (auto hole = nested(*arg.value, false)) return hole;
        }
        return {};
    }
} // namespace AOO::Frontend