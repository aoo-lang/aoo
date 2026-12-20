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
        using ID = Frontend::SemanticTypeID;

        struct Hint : Navigation::InlayHint {
            Frontend::SourceRange expression;
        };

        ExpressionHovers& details;
        const Frontend::AST& ast = details.ast;
        const Boot::AnalysisSession& session = details.session;
        std::vector<const Frontend::FunctionInstance*> definitions = std::vector<const Frontend::FunctionInstance*>(ast.exprs.size());
        std::vector<std::optional<Frontend::ExprID>> groups = std::vector<std::optional<Frontend::ExprID>>(ast.exprs.size());
        std::vector<std::optional<Frontend::ExprID>> conversionWrappers = std::vector<std::optional<Frontend::ExprID>>(ast.exprs.size());
        std::vector<bool> expansions = std::vector<bool>(ast.exprs.size());
        std::vector<bool> instanceSelected = std::vector<bool>(ast.exprs.size());
        std::vector<std::string> casts = std::vector<std::string>(ast.exprs.size());
        std::vector<Frontend::SourceRange> errors;
        std::vector<Hint> hints;
        std::map<std::string, std::string> importedTypeNames;

        inline bool erroneous(Frontend::SourceRange at) const {
            return std::ranges::any_of(errors, [&](Frontend::SourceRange error) {
                return error.begin < at.end && (at.begin < error.end || error.begin == at.begin);
            });
        }

        inline const auto& syntax(Frontend::ExprID id) const { return ast.exprs[id.index].syntax; }

        inline void hint(std::size_t offset, std::string label, Frontend::SourceRange at) {
            hints.push_back({{offset, std::move(label)}, at});
        }

        inline void collectDefinitions() {
            if (!session.genericDefinitions) return;
            const auto& checked = *session.genericDefinitions;
            for (auto i : checked.bodies) {
                const auto& body = checked.types.instances[i];
                if (body.source.file != ast.file) continue;
                for (const auto& [expr, value] : body.expressions) definitions[expr] = &body;
            }
        }

        inline const Frontend::ProgramTypes& types(Frontend::ExprID id) const {
            return definitions[id.index] ? session.genericDefinitions->types : session.types;
        }

        inline const Frontend::TypedExpression& checked(Frontend::ExprID id) const {
            return details.checked(id, definitions[id.index]);
        }

        inline void contextualize() {
            // Expressions are stored after their children. Propagate expansion
            // exclusions through groups before visiting the grouped expression.
            for (std::size_t i = ast.exprs.size(); i-- > 0;) {
                const auto& expression = syntax(Frontend::ExprID{i});
                if (const auto* group = std::get_if<Frontend::GroupExpr>(&expression)) {
                    groups[group->expression.index] = Frontend::ExprID{i};
                    conversionWrappers[group->expression.index] = Frontend::ExprID{i};
                    expansions[group->expression.index] = expansions[i];
                    instanceSelected[group->expression.index] = instanceSelected[i];
                }
                else if (const auto* init = std::get_if<Frontend::InitializerExpr>(&expression)) {
                    for (const auto& item : init->items)
                        if (item.value && (item.spread || item.expansion)) expansions[item.value->index] = true;
                }
                else if (const auto* prefix = std::get_if<Frontend::PrefixExpr>(&expression); prefix && session.names.text(prefix->operation) == "dup")
                    conversionWrappers[prefix->operand.index] = Frontend::ExprID{i};
                else if (const auto* post = std::get_if<Frontend::PostfixExpr>(&expression); post && session.names.text(post->operation) == "!")
                    conversionWrappers[post->operand.index] = Frontend::ExprID{i};
                else if (const auto* branch = std::get_if<Frontend::IfExpr>(&expression); branch && checked(Frontend::ExprID{i}).instanceSelectedBranch) {
                    for (const auto& arm : {branch->thenBranch, branch->otherwise})
                        if (const auto* expr = std::get_if<Frontend::ExprID>(&arm)) instanceSelected[expr->index] = true;
                }
            }
        }

        inline void importedTypes() {
            const auto& scope = session.graph.files.at(ast.file);
            for (const auto& [symbol, binding] : scope.imports) {
                const auto* ref = std::get_if<Frontend::DeclarationRef>(&binding);
                if (!ref || !session.imports.translatedFiles.contains(ref->file)) continue;
                const auto& tree = session.index->files.at(ref->file)->ast;
                const auto* alias = std::get_if<Frontend::AliasDecl>(&tree.decls[ref->declaration.index].syntax);
                if (!alias) continue;
                const auto* use = details.declarations.primary(ref->file, alias->target);
                const auto* target = use && use->target.identity ? std::get_if<Frontend::DeclarationRef>(&*use->target.identity) : nullptr;
                if (!target) continue;
                for (const auto& shape : session.types.table.entries)
                    if (shape.form == Frontend::TypeForm::Nominal && shape.declaration == std::pair{target->file, target->declaration.index})
                        importedTypeNames.try_emplace(shape.name, session.names.text(symbol));
            }
        }

        inline std::string spell(ID type, const Frontend::TypeTable& table) const {
            if (type.index <= Frontend::TypeTable::inferred.index || table.abbreviated(type)) return {};
            auto spelling = table.spelling(type);
            for (const auto& [internal, local] : importedTypeNames)
                for (std::size_t at = spelling.find(internal); at != std::string::npos; at = spelling.find(internal, at + local.size()))
                    spelling.replace(at, internal.size(), local);
            return spelling;
        }

        inline std::string conversion(Frontend::ExprID id, const Frontend::LiteralEvaluator& literals) {
            if (literals.matches(id) || instanceSelected[id.index]) return {};
            if (const auto* leaf = std::get_if<Frontend::LiteralExpr>(&syntax(details.ungroup(id))); leaf && leaf->tokenKind == Frontend::TokenKind::String) return {};
            const auto& value = checked(id);
            if (value.conversions.empty()) return {};
            const auto& table = types(id).table;
            const auto target = value.conversions.back().target;
            // A trait query can supply its truth value in a bool context.
            // The trait implementation object itself cannot be cast.
            if (table[value.type].form == Frontend::TypeForm::TraitImplementation && table[target].name == "bool") return {};
            return spell(target, table);
        }

        static inline bool copies(ID id, const Frontend::ProgramTypes& types) {
            id = types.table.valueType(id);
            const auto found = types.duplication.find(id);
            return types.table[id].form != Frontend::TypeForm::Primitive && found != types.duplication.end() && found->second == Frontend::DupMode::Implicit;
        }

        inline void duplicates(Frontend::ExprID id) {
            const auto at = ast.exprs[id.index].source;
            if (!casts[id.index].empty() || expansions[id.index]) return;
            if (const auto group = groups[id.index]; group && !casts[group->index].empty()) return;
            const auto key = std::pair{ast.file, id.index};
            const auto* definition = definitions[id.index];
            const auto& facts = definition ? session.definitionMIR.implicitCopies : session.mir.implicitCopies;
            const auto inferred = facts.find(key);
            if (inferred == facts.end() || !inferred->second.contains(definition) || !copies(checked(id).type, types(id))) return;
            hint(at.begin, "dup ", at);
        }

        inline void shorthand(Frontend::ExprID id) {
            const auto& info = types(id);
            for (const auto& [offset, value] : checked(id).shorthands) {
                const auto& use = session.resolved.at(ast.file).uses[value.use];
                const auto at = use.range;
                if (erroneous(at)) continue;
                const bool conversion = !value.conversions.empty();
                if (!conversion && !copies(value.type, info)) continue;
                auto name = details.declarations.text(at);
                if (conversion) {
                    auto type = spell(value.conversions.back().target, info.table);
                    if (!type.empty()) hint(at.end, " = " + name + " as " + type, at);
                }
                else hint(at.end, " = dup " + name, at);
            }
        }

        inline void build(std::vector<Navigation::InlayHint>& output) {
            session.forEachDiagnostic([&](const auto& d) {
                if (d.range.file == ast.file && d.severity == Frontend::DiagnosticSeverity::Error) errors.push_back(d.range);
            }, [] {});
            collectDefinitions();
            contextualize();
            importedTypes();
            Frontend::LiteralEvaluator literals{ast, session.names, details.scratch, nullptr, details.literalSubtrees};
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& node = ast.exprs[i];
                if (erroneous(node.source) || expansions[i] || types(Frontend::ExprID{i}).discarded(node.source)) continue;
                const Frontend::ExprID id{i};
                const auto inner = details.ungroup(id);
                if (!std::holds_alternative<Frontend::IfExpr>(syntax(inner)) && !std::holds_alternative<Frontend::MatchExpr>(syntax(inner)))
                    casts[i] = conversion(id, literals);
            }
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const Frontend::ExprID id{i};
                const auto& at = ast.exprs[i].source;
                const auto& expression = syntax(id);
                if (erroneous(at) || expansions[i] || types(id).discarded(at)) continue;
                if (std::holds_alternative<Frontend::InitializerExpr>(expression)) shorthand(id);
                duplicates(id);
                const auto wrapper = conversionWrappers[i];
                if (casts[i].empty() || (wrapper && casts[wrapper->index] == casts[i])) continue;
                if (const auto* unwrap = std::get_if<Frontend::UnwrapExpr>(&expression)) {
                    const auto& value = checked(id);
                    const auto& operand = checked(unwrap->operand);
                    const auto& table = types(unwrap->operand).table;
                    // Unwrapping is only allowed at a declaration or assignment
                    // boundary. Removing pointee mutability commutes with it.
                    if (table[operand.type].form == Frontend::TypeForm::Nullable && value.conversions.size() == 1
                        && value.conversions.front().kind == "removeMutability" && !casts[i].ends_with('?')) {
                        const auto input = ast.exprs[unwrap->operand.index].source;
                        hint(input.end, " as " + casts[i] + "?", input);
                    }
                    continue;
                }
                const bool parens = std::holds_alternative<Frontend::BinaryExpr>(expression) || std::holds_alternative<Frontend::ComparisonExpr>(expression)
                    || std::holds_alternative<Frontend::TraitQueryExpr>(expression) || std::holds_alternative<Frontend::RangeExpr>(expression)
                    || std::holds_alternative<Frontend::IterationExpr>(expression) || std::holds_alternative<Frontend::AssignmentExpr>(expression);
                if (parens) hint(at.begin, "(", at);
                hint(at.end, (parens ? ") as " : " as ") + casts[i], at);
            }
            std::ranges::stable_sort(hints, [](const Hint& a, const Hint& b) {
                if (a.offset != b.offset) return a.offset < b.offset;
                if (a.expression.end == a.offset && b.expression.end == b.offset) return a.expression.begin > b.expression.begin;
                if (a.expression.begin == a.offset && b.expression.begin == b.offset) return a.expression.end > b.expression.end;
                return a.expression.end == a.offset && b.expression.begin == b.offset;
            });
            for (auto& item : hints) output.push_back(std::move(item));
        }
    };
} // namespace AOO::LSP