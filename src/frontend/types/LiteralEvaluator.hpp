#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ExactNumber.hpp"
#include "NumericLiteral.hpp"
#include "semanticTypes.hpp"

namespace AOO {
    struct LiteralEvaluator {
        const AST& ast;
        const Interner& names;
        ProgramTypes& program;
        FunctionInstance* instance;

        std::vector<std::optional<bool>>& literalSubtrees;

        inline bool matches(ExprID id) const {
            auto& cached = literalSubtrees[id.index];
            if (!cached.has_value()) cached = matchSyntax(id);
            return *cached;
        }

        // An explicit suffix is allowed on a single leaf, never inside a folded operator subtree.
        inline SemanticTypeID number(ExprID id, SemanticTypeID expected, std::string_view suffix = {}) {
            auto at = ast.exprs[id.index].source;
            try {
                const auto value = evaluate(id, at);
                const auto target = suffix.empty() ? expected : program.table.primitive(suffix);
                return materialize(id, value, target);
            } catch (const ExactNumber::Error& err) {
                program.diagnostics.push_back({err.code, err.message, at});
                return TypeTable::error;
            }
        }

        inline SemanticTypeID variadicNumber(ExprID id) {
            auto at = ast.exprs[id.index].source;
            try {
                auto value = evaluate(id, at);
                return materialize(id, value, program.table.primitive(value.floating ? "f64" : "i32"));
            } catch (const ExactNumber::Error& err) {
                program.diagnostics.push_back({err.code, err.message, at});
                return TypeTable::error;
            }
        }

        inline SemanticTypeID compare(ExprID id, ExprID left, ExprID right, std::string_view op) {
            auto at = ast.exprs[id.index].source;
            try {
                const auto a = evaluate(left, at);
                const auto b = evaluate(right, at);
                record(id).numericLiteral = true;
                record(id).constantBits = a.compare(b, op);
                return program.table.primitive("bool");
            } catch (const ExactNumber::Error& err) {
                program.diagnostics.push_back({err.code, err.message, at});
                return TypeTable::error;
            }
        }

        inline SemanticTypeID commonBounds(ExprID first, ExprID last) {
            auto at = ast.exprs[first.index].source;
            try {
                const auto lower = evaluate(first, at);
                if (lower.floating || !lower.integral())
                    throw ExactNumber::Error{"type.literal-type", "A range bound must be an integer."};
                const auto upper = evaluate(last, at);
                if (upper.floating || !upper.integral())
                    throw ExactNumber::Error{"type.literal-type", "A range bound must be an integer."};
                const bool signedType = lower.sign() < 0 || upper.sign() < 0;
                for (const unsigned width : {8u, 16u, 32u, 64u}) {
                    const auto a = lower.integerBits(width, signedType);
                    const auto b = upper.integerBits(width, signedType);
                    if (a && b) {
                        const auto type = program.table.primitive((signedType ? "i" : "u") + std::to_string(width));
                        record(first) = {type, {}, a};
                        record(last) = {type, {}, b};
                        record(first).numericLiteral = record(last).numericLiteral = true;
                        record(first).category = record(last).category = ValueCategory::Prvalue;
                        return type;
                    }
                }
                throw ExactNumber::Error{"type.literal-range", "No integer type can hold both range bounds."};
            } catch (const ExactNumber::Error& err) {
                program.diagnostics.push_back({err.code, err.message, at});
                return TypeTable::error;
            }
        }

    private:
        inline bool matchSyntax(ExprID id) const {
            const auto& syntax = ast.exprs[id.index].syntax;
            if (const auto* lit = std::get_if<LiteralExpr>(&syntax)) {
                if (lit->tokenKind != TokenKind::Integer && lit->tokenKind != TokenKind::Float) return false;
                return NumericLiteral(names.text(lit->spelling), lit->tokenKind == TokenKind::Float).suffix.empty();
            }
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) return matches(group->expression);
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                const auto op = names.text(prefix->operation);
                return (op == "+" || op == "-" || op == "!") && matches(prefix->operand);
            }
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                const auto op = names.text(binary->operation);
                return (
                    op == "+"
                    || op == "-"
                    || op == "*"
                    || op == "/"
                    || op == "%"
                    || op == "<<"
                    || op == ">>"
                    || op == "&"
                    || op == "|"
                    || op == "^"
                )
                    && matches(binary->left)
                    && matches(binary->right);
            }
            return false;
        }

        inline TypedExpression& record(ExprID id) { return program.expression(ast.exprs[id.index].source, id, instance); }

        inline ExactNumber evaluate(ExprID id, SourceRange& at) {
            const auto& node = ast.exprs[id.index];
            const auto& syntax = node.syntax;
            at = node.source;
            auto value = [&]() -> ExactNumber {
                if (const auto* lit = std::get_if<LiteralExpr>(&syntax))
                    return ExactNumber::parse(NumericLiteral(names.text(lit->spelling), lit->tokenKind == TokenKind::Float));
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) return evaluate(group->expression, at);
                if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                    auto child = evaluate(prefix->operand, at);
                    at = node.source;
                    const auto op = names.text(prefix->operation);
                    if (op == "!") throw ExactNumber::Error{"type.literal-width", "Bitwise complement requires a typed operand. Add a type suffix."};
                    if (op == "-") child.negate();
                    return child;
                }
                const auto& binary = std::get<BinaryExpr>(syntax);
                auto left = evaluate(binary.left, at);
                const auto right = evaluate(binary.right, at);
                at = node.source;
                left.apply(names.text(binary.operation), right);
                return left;
            }();
            at = node.source;
            record(id).category = ValueCategory::Prvalue;
            record(id).type = program.table.intern({TypeForm::Literal, value.floating ? "untyped float" : "untyped integer"});
            return value;
        }

        inline SemanticTypeID materialize(ExprID id, const ExactNumber& value, SemanticTypeID target) {
            record(id).numericLiteral = true;
            if (target == TypeTable::inferred || (target == TypeTable::deferred && value.floating))
                throw ExactNumber::Error{"type.literal-type", "Give this numeric literal expression an explicit type or suffix."};
            if (target == TypeTable::deferred) {
                if (!value.integral()) throw ExactNumber::Error{"type.literal-type", "A fractional value needs a floating-point type."};
                const bool signedType = value.sign() < 0;
                for (const unsigned width : {8u, 16u, 32u, 64u}) {
                    if (auto bits = value.integerBits(width, signedType)) {
                        record(id).constantBits = *bits;
                        return program.table.primitive((signedType ? "i" : "u") + std::to_string(width));
                    }
                }
                throw ExactNumber::Error{"type.literal-range", "The result is outside the supported integer range."};
            }
            const auto& shape = program.table[target];
            const auto width = TypeTable::width(shape.name);
            if (shape.form != TypeForm::Primitive || !width)
                throw ExactNumber::Error{"type.literal-type", "A numeric literal cannot have type " + program.table.spelling(target) + "."};
            std::optional<std::uint64_t> bits;
            if (shape.name.front() == 'f') bits = value.floatBits(width);
            else {
                if (value.floating || !value.integral())
                    throw ExactNumber::Error{"type.literal-type", "This literal expression requires a floating-point type."};
                bits = value.integerBits(width, shape.name.front() == 'i');
            }
            if (!bits) throw ExactNumber::Error{"type.literal-range", "The result is outside the range of " + shape.name + "."};
            record(id).constantBits = *bits;
            return target;
        }
    };
} // namespace AOO