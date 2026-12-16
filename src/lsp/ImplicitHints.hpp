#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "ExpressionHovers.hpp"

namespace AOO::LSP {
    struct ImplicitHints {
        using ID = SemanticTypeID;

        struct Hint : Navigation::InlayHint {
            SourceRange expression;
        };

        ExpressionHovers& details;
        const AST& ast = details.ast;
        const Boot::AnalysisSession& session = details.session;
        std::vector<const FunctionInstance*> definitions = std::vector<const FunctionInstance*>(ast.exprs.size());
        std::map<std::size_t, std::vector<const FunctionInstance*>> instances;
        std::vector<std::optional<ExprID>> groups = std::vector<std::optional<ExprID>>(ast.exprs.size());
        std::vector<std::optional<ExprID>> conversionWrappers = std::vector<std::optional<ExprID>>(ast.exprs.size());
        std::vector<bool> expansions = std::vector<bool>(ast.exprs.size());
        std::vector<std::string> casts = std::vector<std::string>(ast.exprs.size());
        std::vector<SourceRange> errors;
        std::vector<Hint> hints;
        std::map<std::string, std::string> importedTypeNames;

        inline bool erroneous(SourceRange at) const {
            return std::ranges::any_of(errors, [&](SourceRange error) {
                return error.begin < at.end && (at.begin < error.end || error.begin == at.begin);
            });
        }

        inline const auto& syntax(ExprID id) const { return ast.exprs[id.index].syntax; }

        inline void hint(std::size_t offset, std::string label, SourceRange at) {
            hints.push_back({{offset, std::move(label)}, at});
        }

        inline void collectDefinitions() {
            if (!session.genericDefinitions) return;
            const auto& checked = *session.genericDefinitions;
            for (auto i : checked.bodies) {
                const auto& body = checked.types.instances[i];
                if (body.source.file != ast.file) continue;
                instances.try_emplace(body.declaration.index);
                for (const auto& [expr, value] : body.expressions) definitions[expr] = &body;
            }
            for (const auto& instance : session.types.instances) {
                if (instance.source.file != ast.file || instance.statements.empty()) continue;
                if (const auto body = instances.find(instance.declaration.index); body != instances.end())
                    body->second.push_back(&instance);
            }
        }

        inline bool allInstances(ExprID id, auto agrees) const {
            const auto* definition = definitions[id.index];
            if (!definition) return true;
            for (const auto* instance : instances.at(definition->declaration.index)) {
                const auto found = instance->expressions.find(id.index);
                if (found == instance->expressions.end() || !agrees(instance, found->second)) return false;
            }
            return true;
        }

        inline const ProgramTypes& types(ExprID id) const {
            return definitions[id.index] ? session.genericDefinitions->types : session.types;
        }

        inline const TypedExpression& checked(ExprID id) const {
            return details.checked(id, definitions[id.index]);
        }

        inline void contextualize() {
            // Expressions are stored after their children. Propagate expansion
            // exclusions through groups before visiting the grouped expression.
            for (std::size_t i = ast.exprs.size(); i-- > 0;) {
                const auto& expression = syntax(ExprID{i});
                if (const auto* group = std::get_if<GroupExpr>(&expression)) {
                    groups[group->expression.index] = ExprID{i};
                    conversionWrappers[group->expression.index] = ExprID{i};
                    expansions[group->expression.index] = expansions[i];
                }
                else if (const auto* init = std::get_if<InitializerExpr>(&expression)) {
                    for (const auto& item : init->items)
                        if (item.value && (item.spread || item.expansion)) expansions[item.value->index] = true;
                }
                else if (const auto* prefix = std::get_if<PrefixExpr>(&expression); prefix && session.names.text(prefix->operation) == "dup")
                    conversionWrappers[prefix->operand.index] = ExprID{i};
                else if (const auto* post = std::get_if<PostfixExpr>(&expression); post && session.names.text(post->operation) == "!")
                    conversionWrappers[post->operand.index] = ExprID{i};
            }
        }

        inline void importedTypes() {
            const auto& scope = session.graph.files.at(ast.file);
            for (const auto& [symbol, binding] : scope.imports) {
                const auto* ref = std::get_if<DeclarationRef>(&binding);
                if (!ref || !session.imports.translatedFiles.contains(ref->file)) continue;
                const auto& tree = session.index->files.at(ref->file)->ast;
                const auto* alias = std::get_if<AliasDecl>(&tree.decls[ref->declaration.index].syntax);
                if (!alias) continue;
                const auto* use = details.declarations.primary(ref->file, alias->target);
                const auto* target = use && use->target.identity ? std::get_if<DeclarationRef>(&*use->target.identity) : nullptr;
                if (!target) continue;
                for (const auto& shape : session.types.table.entries)
                    if (shape.form == TypeForm::Nominal && shape.declaration == std::pair{target->file, target->declaration.index})
                        importedTypeNames.try_emplace(shape.name, session.names.text(symbol));
            }
        }

        inline std::string spell(ID type, const TypeTable& table) const {
            if (type.index <= TypeTable::inferred.index || table.abbreviated(type)) return {};
            auto spelling = table.spelling(type);
            for (const auto& [internal, local] : importedTypeNames)
                for (std::size_t at = spelling.find(internal); at != std::string::npos; at = spelling.find(internal, at + local.size()))
                    spelling.replace(at, internal.size(), local);
            return spelling;
        }

        // Types inherited from the ordinary check keep their IDs in the
        // definition check. Symbolic types may instead become concrete in an
        // instance, while retaining the same conversion steps.
        inline bool sameType(ID symbolic, ID concrete, const TypeTable& table) const {
            if (symbolic == concrete && symbolic.index < session.types.table.entries.size()) return true;
            const auto& a = table[symbolic];
            const auto& b = session.types.table[concrete];
            if (a.form == TypeForm::Parameter || a.form == TypeForm::ValueParameter) return true;
            if (a.form != b.form || a.name != b.name || a.declaration != b.declaration
                || a.parts.size() != b.parts.size() || a.captures.size() != b.captures.size() || a.transfers != b.transfers
                || (a.length && a.length != b.length) || a.bits != b.bits) return false;
            for (std::size_t i = 0; i < a.parts.size(); ++i)
                if (!sameType(a.parts[i], b.parts[i], table)) return false;
            for (std::size_t i = 0; i < a.captures.size(); ++i)
                if (!sameType(a.captures[i], b.captures[i], table)) return false;
            return true;
        }

        inline bool sameConversion(ID from, const std::vector<ImplicitConversion>& conversions, ID other,
            const std::vector<ImplicitConversion>& actual, const TypeTable& table) const {
            if (conversions.size() != actual.size() || !sameType(from, other, table)) return false;
            for (std::size_t i = 0; i < conversions.size(); ++i)
                if (conversions[i].kind != actual[i].kind || !sameType(conversions[i].target, actual[i].target, table)) return false;
            return true;
        }

        inline std::string conversion(ExprID id, const LiteralEvaluator& literals) {
            if (literals.matches(id)) return {};
            if (const auto* leaf = std::get_if<LiteralExpr>(&syntax(details.ungroup(id))); leaf && leaf->tokenKind == TokenKind::String) return {};
            const auto& value = checked(id);
            if (value.conversions.empty()) return {};
            const auto& table = types(id).table;
            const auto target = value.conversions.back().target;
            // A trait query can supply its truth value in a bool context.
            // The trait implementation object itself cannot be cast.
            if (table[value.type].form == TypeForm::TraitImplementation && table[target].name == "bool") return {};
            if (!allInstances(id, [&](const auto*, const auto& actual) {
                return sameConversion(value.type, value.conversions, actual.type, actual.conversions, table);
            })) return {};
            return spell(target, table);
        }

        static inline bool copies(ID id, const ProgramTypes& types) {
            id = types.table.valueType(id);
            const auto found = types.duplication.find(id);
            return types.table[id].form != TypeForm::Primitive && found != types.duplication.end() && found->second == DupMode::Implicit;
        }

        inline void duplicates(ExprID id) {
            const auto at = ast.exprs[id.index].source;
            if (!casts[id.index].empty() || expansions[id.index]) return;
            if (const auto group = groups[id.index]; group && !casts[group->index].empty()) return;
            const auto key = std::pair{ast.file, id.index};
            const auto* definition = definitions[id.index];
            const auto& facts = definition ? session.definitionMIR.implicitCopies : session.mir.implicitCopies;
            const auto inferred = facts.find(key);
            if (inferred == facts.end() || !inferred->second.contains(definition) || !copies(checked(id).type, types(id))) return;
            const auto actual = session.mir.implicitCopies.find(key);
            if (!allInstances(id, [&](const auto* instance, const auto& value) {
                return actual != session.mir.implicitCopies.end() && actual->second.contains(instance)
                    && sameType(checked(id).type, value.type, types(id).table);
            })) return;
            hint(at.begin, "dup ", at);
        }

        inline void shorthand(ExprID id) {
            const auto& info = types(id);
            for (const auto& [offset, value] : checked(id).shorthands) {
                const auto& use = session.resolved.at(ast.file).uses[value.use];
                const auto at = use.range;
                if (erroneous(at)) continue;
                const bool conversion = !value.conversions.empty();
                if (!conversion && !copies(value.type, info)) continue;
                const auto agrees = [&](const auto*, const TypedExpression& actual) {
                    const auto& fields = actual.shorthands;
                    const auto found = std::ranges::find(fields, offset, &std::pair<std::size_t, TypedShorthand>::first);
                    return found != fields.end()
                        && sameConversion(value.type, value.conversions, found->second.type, found->second.conversions, info.table)
                        && (conversion || copies(found->second.type, session.types));
                };
                if (!allInstances(id, agrees)) continue;
                auto name = details.declarations.text(at);
                if (conversion) {
                    auto type = spell(value.conversions.back().target, info.table);
                    if (!type.empty()) hint(at.end, " = " + name + " as " + type, at);
                }
                else hint(at.end, " = dup " + name, at);
            }
        }

        inline void build() {
            session.forEachDiagnostic([&](const auto& d) {
                if (d.range.file == ast.file && d.severity == DiagnosticSeverity::Error) errors.push_back(d.range);
            }, [] {});
            collectDefinitions();
            contextualize();
            importedTypes();
            LiteralEvaluator literals{ast, session.names, details.scratch, nullptr, details.literalSubtrees};
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& node = ast.exprs[i];
                if (erroneous(node.source) || expansions[i] || session.types.discarded(node.source)) continue;
                const ExprID id{i};
                const auto inner = details.ungroup(id);
                if (!std::holds_alternative<IfExpr>(syntax(inner)) && !std::holds_alternative<MatchExpr>(syntax(inner)))
                    casts[i] = conversion(id, literals);
            }
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const ExprID id{i};
                const auto& at = ast.exprs[i].source;
                const auto& expression = syntax(id);
                if (erroneous(at) || expansions[i] || session.types.discarded(at)) continue;
                if (std::holds_alternative<InitializerExpr>(expression)) shorthand(id);
                duplicates(id);
                const auto wrapper = conversionWrappers[i];
                if (casts[i].empty() || (wrapper && casts[wrapper->index] == casts[i])) continue;
                if (const auto* unwrap = std::get_if<UnwrapExpr>(&expression)) {
                    const auto& value = checked(id);
                    const auto& operand = checked(unwrap->operand);
                    const auto& table = types(unwrap->operand).table;
                    // Unwrapping is only allowed at a declaration or assignment
                    // boundary. Removing pointee mutability commutes with it.
                    if (table[operand.type].form == TypeForm::Nullable && value.conversions.size() == 1
                        && value.conversions.front().kind == "removeMutability" && !casts[i].ends_with('?')) {
                        const auto input = ast.exprs[unwrap->operand.index].source;
                        hint(input.end, " as " + casts[i] + "?", input);
                    }
                    continue;
                }
                const bool parens = std::holds_alternative<BinaryExpr>(expression) || std::holds_alternative<ComparisonExpr>(expression)
                    || std::holds_alternative<TraitQueryExpr>(expression) || std::holds_alternative<RangeExpr>(expression)
                    || std::holds_alternative<IterationExpr>(expression) || std::holds_alternative<AssignmentExpr>(expression);
                if (parens) hint(at.begin, "(", at);
                hint(at.end, (parens ? ") as " : " as ") + casts[i], at);
            }
            std::ranges::stable_sort(hints, [](const Hint& a, const Hint& b) {
                if (a.offset != b.offset) return a.offset < b.offset;
                if (a.expression.end == a.offset && b.expression.end == b.offset) return a.expression.begin > b.expression.begin;
                if (a.expression.begin == a.offset && b.expression.begin == b.offset) return a.expression.end > b.expression.end;
                return a.expression.end == a.offset && b.expression.begin == b.offset;
            });
            for (auto& item : hints) details.result.hints.push_back(std::move(item));
        }
    };
} // namespace AOO::LSP