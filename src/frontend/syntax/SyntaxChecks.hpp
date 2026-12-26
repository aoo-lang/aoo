#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "cst.hpp"
#include "source.hpp"

namespace AOO::Frontend::detail {
    struct SyntaxChecks {
        const SourceFile& source;
        ParseResult& tree;

        inline void run() {
            for (const auto& parent : tree.nodes) {
                if (parent.kind == K::OperatorDecl) checkOperator(parent);
                for (std::size_t i = 0; i < parent.children.size(); ++i) {
                    const auto& node = tree.nodes[parent.children[i]];
                    if (i == 1 && (parent.kind == K::NamedArgument || parent.kind == K::NamedComptimeArgument || parent.kind == K::PackExpansion)
                        && spelling(node) == "=") {
                        report(node, "parse.named-argument-separator", "Named arguments use `:=` instead of `=`.");
                        tree.diagnostics.back().fixes.push_back({"Replace `=` with `:=`", {{node.leaf->range, ":="}}, true});
                    }
                    if (node.kind == K::MatchBody) checkMatch(node, parent, i);
                    if (node.kind == K::RangeExpression || node.kind == K::RangeType) checkRange(node, parent, i);
                    if (parent.kind != K::GroupedType && parent.kind != K::GroupedExpression) checkBuiltin(node, parent, i);
                }
            }
        }

    private:
        using K = CSTKind;

        inline std::string_view spelling(const CSTNode& node) const {
            if (!node.leaf) return {};
            const auto range = node.leaf->range;
            return source.bytes().substr(range.begin, range.end - range.begin);
        }

        inline void report(const CSTNode& token, std::string code, std::string message, std::string help = {}) {
            tree.diagnostics.push_back({std::move(code), std::move(message), token.leaf->range, {}, DiagnosticSeverity::Error, {}, std::move(help)});
        }

        inline const CSTNode& ungroup(const CSTNode& node) const {
            auto current = &node;
            while ((current->kind == K::GroupedType || current->kind == K::GroupedExpression) && current->children.size() == 3) {
                current = &tree.nodes[current->children[1]];
            }
            return *current;
        }

        inline void checkMatch(const CSTNode& body, const CSTNode& parent, std::size_t index) {
            if (body.children.size() != 3) return;
            const auto& arm = tree.nodes[body.children[1]];
            if (arm.kind != K::MatchArm || arm.children.empty()) return;
            const auto& token = tree.nodes[arm.children.front()];
            if (spelling(token) != "else") return;
            std::string help;
            if (parent.kind == K::UnwrapHandler) help = "Write a block handler after `else`, using `break value;` for a fallback.";
            else {
                help = "Write the arm body directly.";
                const auto& subject = ungroup(tree.nodes[parent.children[index - 1]]);
                if (subject.kind == K::PrefixExpression && subject.children.size() == 2 && spelling(tree.nodes[subject.children.front()]) == "~") {
                    const auto& place = ungroup(tree.nodes[subject.children.back()]);
                    if (place.kind == K::NameExpression && place.children.size() == 1)
                        help += " Then write " + diagnosticCode("~" + std::string(spelling(tree.nodes[place.children.front()])) + ";") + ".";
                    else help += " Then void the consumed place with `~`.";
                }
                else help += " Evaluate the matched expression first if it has side effects.";
            }
            report(token, "parse.match-only-else", "A `match` with only an `else` arm always runs that arm.", std::move(help));
        }

        inline void checkRange(const CSTNode& node, const CSTNode& parent, std::size_t index) {
            for (std::size_t i = 0; i < node.children.size(); ++i) {
                const auto& op = tree.nodes[node.children[i]];
                const auto word = spelling(op);
                if (word != ".." && word != "..=") continue;
                const bool start = i != 0 && tree.nodes[node.children[i - 1]].kind != K::Missing;
                const bool end = i + 1 < node.children.size() && tree.nodes[node.children[i + 1]].kind != K::Missing;
                if (start && end) return;
                if (node.kind == K::RangeType) {
                    report(op, "parse.range-type-bounds", "Write both bound types of a range.");
                }
                else if (word == "..=" && !end) {
                    report(op, "parse.range-inclusive-end", "An inclusive range needs an end.", "For an open-ended slice, use `..`.");
                }
                else if (parent.kind != K::SliceExpression || index != 2) {
                    report(op, "parse.range-bounds", "Write both range bounds. A bound may be omitted only in the whole index of a slice.");
                }
                return;
            }
        }

        inline void checkBuiltin(const CSTNode& child, const CSTNode& parent, std::size_t index) {
            const auto& type = ungroup(child);
            if (type.kind != K::BuiltinType || type.children.empty()) return;
            const auto& token = tree.nodes[type.children.front()];
            const auto kind = parent.kind;
            if (spelling(token) == "^") {
                const bool result = ((kind == K::FunctionDecl || kind == K::OperatorDecl || kind == K::FunctionType) && index == 0)
                    || (kind == K::LambdaExpression && index == 1)
                    || (kind == K::IteratorType && index == 2)
                    || kind == K::ComptimeArgument
                    || kind == K::NamedComptimeArgument
                    || (kind == K::ComparisonExpression && parent.children.size() == 3
                        && (spelling(tree.nodes[parent.children[1]]) == "==" || spelling(tree.nodes[parent.children[1]]) == "!="))
                    || (kind == K::ClosureType && index + 1 < parent.children.size() && tree.nodes[parent.children[index + 1]].kind == K::CallableParameters);
                if (result) return;
                if (
                    index == 0
                    && (
                        kind == K::MutableType
                        || kind == K::PointerType
                        || kind == K::NullableType
                        || kind == K::SliceType
                        || kind == K::ArrayType
                        || kind == K::QualifiedType
                    )
                ) {
                    report(token, "parse.noreturn-postfix", "A postfix type construct cannot be applied to `^`.");
                }
                else report(token, "parse.noreturn-context", "Write `^` as a return type, a compile-time type argument, or an equality operand.");
            }
            else if (spelling(token) == "void") {
                if (
                    kind == K::VariableDecl
                    || kind == K::Parameter
                    || kind == K::CallableParameter
                    || kind == K::FieldDecl
                    || kind == K::FieldRequirement
                    || kind == K::VariantDecl
                    || (kind == K::ArrayType && index == 0)
                ) {
                    report(token, "parse.void-storage", "A variable, field, parameter, array element or variant payload cannot be declared with the type `void`.");
                }
            }
        }

        inline void checkOperator(const CSTNode& op) {
            std::string name;
            bool afterKeyword = false;
            for (const auto child : op.children) {
                const auto& node = tree.nodes[child];
                if (!afterKeyword) {
                    afterKeyword = spelling(node) == "op";
                }
                else if (node.kind == K::Token) name += spelling(node);
                else if (node.kind == K::Parameters) {
                    checkOperands(node, name);
                    return;
                }
            }
        }

        inline void checkOperands(const CSTNode& params, std::string_view name) {
            const bool conversion = name.empty();
            const bool mutableReceiver = name == "++" || name == "--" || name == "[]!" || name == "[..]!" || name == "in!";
            bool sawOperand = false;
            for (const auto child : params.children) {
                const auto& param = tree.nodes[child];
                if (param.kind != K::Parameter && param.kind != K::Receiver) continue;
                const bool receiver = param.kind == K::Receiver;
                const CSTNode* self = nullptr;
                bool transfer = false;
                bool mutableView = false;
                for (const auto part : param.children) {
                    const auto& node = ungroup(tree.nodes[part]);
                    const auto word = spelling(node);
                    if (word == "self") self = &node;
                    else if (word == "~") {
                        transfer = true;
                        if (!(receiver && conversion)) report(node, "parse.operator-transfer", "This operator operand must be an immutable view.");
                    }
                    else if (word == "!") {
                        mutableView = true;
                        if (!(receiver && mutableReceiver)) report(node, "parse.operator-mutability", "This operator requires an immutable receiver.");
                    }
                    else if (node.kind == K::MutableType && !node.children.empty()) {
                        const auto& marker = tree.nodes[node.children.back()];
                        if (spelling(marker) == "!") report(marker, "parse.operator-mutability", "This operator requires an immutable operand.");
                    }
                }
                if (self && sawOperand && (name == "==" || name == "<" || name == ">")) {
                    const std::string replacement = name == "<" ? "op>" : name == ">" ? "op<" : "op==";
                    report(*self, "parse.comparison-receiver", "A comparison operator takes its receiver first.",
                        "Write " + diagnosticCode(replacement + "(self, U other)") + " with the other operand second.");
                }
                sawOperand = true;
                if (self && conversion && !transfer) report(*self, "parse.operator-receiver", "A conversion operator requires a `~self` receiver.");
                if (self && mutableReceiver && !mutableView) report(*self, "parse.operator-receiver", "This operator requires a `self!` receiver.");
            }
        }
    };
} // namespace AOO::Frontend::detail