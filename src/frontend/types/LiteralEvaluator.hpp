#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "ExactNumber.hpp"
#include "NumericLiteral.hpp"
#include "semanticTypes.hpp"

namespace AOO::Frontend {
    struct LiteralEvaluator {
        const AST& ast;
        const Interner& names;
        ProgramTypes& program;
        FunctionInstance* instance;

        std::vector<std::optional<bool>>& literalSubtrees;
        bool shortCircuited = false;
        bool* explainedError = nullptr;
        std::function<TypedExpression&(ExprID)> recordExpression;

        inline bool fits(ExprID id, SemanticTypeID target) {
            auto at = ast.exprs[id.index].source;
            const auto& shape = program.table[target];
            const auto width = TypeTable::width(shape.name);
            if (shape.form != TypeForm::Primitive || !width) return false;
            try {
                const auto value = evaluate(id, at, false);
                if (shape.name.front() == 'f') return value.floatBits(width).has_value();
                return !value.floating && value.integral() && value.integerBits(width, shape.name.front() == 'i').has_value();
            } catch (const ExactNumber::Error&) {
                return false;
            }
        }

        inline bool matches(ExprID id) const {
            auto& cached = literalSubtrees[id.index];
            if (!cached.has_value()) cached = matchSyntax(id);
            return *cached;
        }

        inline std::optional<std::uint64_t> integerValue(ExprID id, unsigned width, bool signedType) {
            auto at = ast.exprs[id.index].source;
            try {
                const auto value = evaluate(id, at, false);
                if (!value.floating && value.integral()) return value.integerBits(width, signedType);
            } catch (const ExactNumber::Error&) {}
            return {};
        }

        inline std::string_view signedSuffix(ExprID operand) const {
            while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[operand.index].syntax)) operand = group->expression;
            const auto* literal = std::get_if<LiteralExpr>(&ast.exprs[operand.index].syntax);
            if (!literal || literal->tokenKind != TokenKind::Integer) return {};
            const auto suffix = NumericLiteral(names.text(literal->spelling), false).suffix;
            return suffix.starts_with('i') ? suffix : std::string_view{};
        }

        // A single signed literal can include its directly enclosing negation.
        inline SemanticTypeID number(ExprID id, SemanticTypeID expected, std::string_view suffix = {}) {
            auto at = ast.exprs[id.index].source;
            const auto target = suffix.empty() ? expected : program.table.primitive(suffix);
            try {
                const auto value = evaluate(id, at, suffix.empty() || std::holds_alternative<LiteralExpr>(ast.exprs[id.index].syntax));
                return materialize(id, value, target);
            } catch (const ExactNumber::Error& err) {
                const auto& shape = program.table[target];
                if (shortCircuited && arithmeticFailure(err) && shape.form == TypeForm::Primitive && TypeTable::width(shape.name)) {
                    record(id).unevaluatedConstant = true;
                    return target;
                }
                return report(err, at);
            }
        }

        inline SemanticTypeID variadicNumber(ExprID id) {
            auto at = ast.exprs[id.index].source;
            try {
                auto value = evaluate(id, at);
                return materialize(id, value, program.table.primitive(value.floating ? "f64" : "i32"));
            } catch (const ExactNumber::Error& err) {
                return report(err, at);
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
                if (shortCircuited && arithmeticFailure(err)) {
                    record(id).unevaluatedConstant = true;
                    return program.table.primitive("bool");
                }
                return report(err, at);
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
                return report(err, at);
            }
        }

    private:
        inline SemanticTypeID report(const ExactNumber::Error& issue, SourceRange at) {
            if (explainedError) *explainedError = true;
            program.diagnostics.push_back({.code = issue.code, .message = issue.message, .range = at, .help = issue.help});
            return TypeTable::error;
        }
        static inline bool arithmeticFailure(const ExactNumber::Error& error) {
            return error.code == "type.literal-zero" || error.code == "type.literal-shift";
        }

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

        inline TypedExpression& record(ExprID id) {
            if (recordExpression) return recordExpression(id);
            return program.expression(ast.exprs[id.index].source, id, instance);
        }

        inline ExactNumber evaluate(ExprID id, SourceRange& at, bool recordTypes = true) {
            const auto& node = ast.exprs[id.index];
            const auto& syntax = node.syntax;
            at = node.source;
            auto value = [&]() -> ExactNumber {
                if (const auto* lit = std::get_if<LiteralExpr>(&syntax))
                    return ExactNumber::parse(NumericLiteral(names.text(lit->spelling), lit->tokenKind == TokenKind::Float));
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) return evaluate(group->expression, at, recordTypes);
                if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                    auto child = evaluate(prefix->operand, at, recordTypes);
                    at = node.source;
                    const auto op = names.text(prefix->operation);
                    if (op == "!") throw ExactNumber::Error{"type.literal-width", "Bitwise complement requires a typed operand.", "Add a type suffix."};
                    if (op == "-") child.negate();
                    return child;
                }
                const auto& binary = std::get<BinaryExpr>(syntax);
                auto left = evaluate(binary.left, at, recordTypes);
                const auto right = evaluate(binary.right, at, recordTypes);
                at = node.source;
                left.apply(names.text(binary.operation), right);
                return left;
            }();
            at = node.source;
            if (recordTypes) {
                record(id).category = ValueCategory::Prvalue;
                record(id).type = program.table.intern({TypeForm::Literal, value.floating ? "untyped float" : "untyped integer"});
            }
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
                throw ExactNumber::Error{"type.literal-type", "A numeric literal cannot have type " + diagnosticCode(program.table.spelling(target)) + "."};
            std::optional<std::uint64_t> bits;
            if (shape.name.front() == 'f') bits = value.floatBits(width);
            else {
                if (value.floating || !value.integral())
                    throw ExactNumber::Error{"type.literal-type", "This literal expression requires a floating-point type."};
                bits = value.integerBits(width, shape.name.front() == 'i');
            }
            if (!bits) throw ExactNumber::Error{"type.literal-range", "The result is outside the range of " + diagnosticCode(shape.name) + "."};
            record(id).constantBits = *bits;
            return target;
        }
    };
} // namespace AOO::Frontend