#pragma once

#include "HoverBuilder.hpp"

namespace AOO::LSP {
    struct DefaultHovers {
        using Selections = Frontend::ProgramTypes::DefaultSelections;
        using Selection = Frontend::ProgramTypes::DefaultSelection;

        struct Preview {
            std::string value;
            std::string fields;
            std::string docs;
            inline bool operator==(const Preview&) const = default;
        };

        const HoverBuilder& hover;
        std::map<std::size_t, std::pair<const Selections*, const Selections*>> sites;

        inline DefaultHovers(const HoverBuilder& hover, Frontend::FileID file, const Frontend::ParseResult& parsed) : hover(hover) {
            const auto collect = [&](const Frontend::ProgramTypes& types, bool symbolic) {
                const auto found = types.defaultPlaceholders.find(file);
                if (found == types.defaultPlaceholders.end()) return;
                for (const auto& [origin, values] : found->second) {
                    if (origin >= parsed.nodes.size()) continue;
                    for (auto child : parsed.nodes[origin].children) {
                        const auto& leaf = parsed.nodes[child].leaf;
                        if (!leaf || hover.declarations.text(leaf->range) != "auto") continue;
                        auto& [declared, observed] = sites[leaf->range.begin];
                        (symbolic ? declared : observed) = &values;
                        break;
                    }
                }
            };
            collect(hover.session.types, false);
            if (hover.session.genericDefinitions) collect(hover.session.genericDefinitions->types, true);
        }

        inline void describe(Navigation::Hover& result) const {
            const auto site = sites.find(result.range.begin);
            if (site == sites.end()) return;
            const auto [declared, observed] = site->second;
            const auto observedSource = observed ? shared(*observed) : std::nullopt;
            auto common = declared ? shared(*declared) : observedSource;
            if (!common) common = observedSource;
            if (common) {
                apply(result, *common);
                if (!observed || observed->size() < 2) return;
            }
            if (!observed) return;
            const bool sameSource = common && observedSource == common;

            HoverBuilder::Results rows;
            std::optional<std::string> docs;
            std::set<std::string> values;
            for (const auto& [instance, selection] : *observed) {
                if (!instance || !selection) return;
                const auto display = preview(*selection);
                if (!display) return;
                const auto& caller = hover.session.types.instances.at(*instance);
                auto text = display->fields.empty() ? "auto = " + display->value : display->fields;
                if (sameSource) {
                    auto actual = evaluated(*selection, caller);
                    if (actual.empty()) return;
                    values.insert(actual);
                    text = std::move(actual);
                }
                else values.insert(text);
                rows.add({}, std::move(text), &caller);
                if (!docs) docs = display->docs;
                else if (*docs != display->docs) docs->clear();
            }
            if (values.size() < 2) return;
            auto limits = hoverDisplayLimits;
            const auto lines = std::ranges::count(result.code, '\n') + 2;
            const auto characters = HoverBuilder::characters(result.code) + 2;
            if (static_cast<std::size_t>(lines) >= limits.instanceLines || characters >= limits.instanceCharacters) return;
            limits.instanceLines -= lines;
            limits.instanceCharacters -= characters;
            const auto formatted = hover.format(rows, limits);
            if (formatted.empty()) return;
            result.code += "\n\n" + formatted;
            if (docs && !docs->empty()) result.documentation = *docs;
        }

    private:
        inline std::optional<Preview> shared(const Selections& selections) const {
            std::optional<Preview> common;
            for (const auto& [instance, selection] : selections) {
                if (!selection) return {};
                auto display = preview(*selection);
                if (!display || (common && *common != *display)) return {};
                if (!common) common = std::move(display);
            }
            return common;
        }

        static inline void apply(Navigation::Hover& result, const Preview& display) {
            result.code += display.fields.empty() ? " = " + display.value : "\n\n" + display.fields;
            result.documentation = display.docs;
        }

        inline std::string evaluated(const Selection& selection, const Frontend::FunctionInstance& caller) const {
            if (const auto* comptime = std::get_if<Frontend::ProgramTypes::ComptimeDefault>(&selection)) {
                const auto item = argument(comptime->value);
                return item.empty() ? std::string{} : "auto = " + item;
            }
            if (const auto* fields = std::get_if<Frontend::ProgramTypes::FieldsDefault>(&selection))
                return fieldValues(*fields);
            const auto* runtime = std::get_if<Frontend::ProgramTypes::RuntimeDefault>(&selection);
            if (!runtime || runtime->severalSelections) return {};
            const auto* expressions = &caller.expressions;
            if (!runtime->expansion.empty()) {
                const auto found = caller.expansions.find(runtime->expansion);
                if (found != caller.expansions.end() && found->second.expressions.contains(runtime->callee.index))
                    expressions = &found->second.expressions;
            }
            const auto found = expressions->find(runtime->callee.index);
            if (found == expressions->end()) return {};
            const auto& callee = found->second;
            const auto& param = *runtime->parameter;
            if (callee.traitDeclaration) {
                const auto value = std::ranges::find(callee.traitDefaults, runtime->slot, &std::pair<std::size_t, Frontend::SemanticTypeID>::first);
                const auto item = value != callee.traitDefaults.end() && !param.pack ? argument(value->second) : std::string{};
                return item.empty() ? std::string{} : "auto = " + item;
            }
            if (!callee.instance) return {};
            const auto& instance = hover.session.types.instances.at(*callee.instance);
            if (param.at.source.file != instance.source.file || !instance.contains(param.at.source)) return {};
            std::string text;
            const auto count = std::min(param.defaults.size(), hoverDisplayLimits.packElements);
            for (std::size_t i = 0; i < count; ++i) {
                const auto at = instance.parameterDefaults.find(param.defaults[i].index);
                if (at == instance.parameterDefaults.end()) return {};
                const auto item = argument(at->second);
                if (item.empty()) return {};
                if (i) text += ", ";
                text += item;
            }
            if (param.pack) text = "(pack " + text + (count < param.defaults.size() ? ", ...)" : ")");
            return "auto = " + text;
        }

        inline std::string argument(Frontend::SemanticTypeID value) const {
            if (value.index <= Frontend::TypeTable::inferred.index) return {};
            const auto rendered = hover.argumentSpelling(value);
            return HoverBuilder::characters(rendered) <= hoverDisplayLimits.conditionValueCharacters ? rendered : std::string{};
        }

        inline const Frontend::FieldBinding& field(const Frontend::DeclarationRef& ref) const {
            const auto& ast = hover.session.index->files.at(ref.file)->ast;
            return std::get<Frontend::FieldDecl>(ast.decls[ref.declaration.index].syntax).fields[ref.declarator];
        }

        inline std::string fieldValues(const Frontend::ProgramTypes::FieldsDefault& selection) const {
            const auto& values = hover.session.types.fieldDefaultValues;
            const auto count = std::min(selection.fields.size(), hoverDisplayLimits.instanceLines - 3);
            std::string rendered;
            for (std::size_t i = 0; i < count; ++i) {
                const auto& ref = selection.fields[i];
                const auto& binding = field(ref);
                if (!binding.name || !binding.initializer) return {};
                const auto id = binding.initializer->index;
                auto item = values.find({selection.owner, ref.file, id});
                if (item == values.end()) item = values.find({Frontend::TypeTable::deferred, ref.file, id});
                if (item == values.end()) return {};
                const auto actual = argument(item->second);
                if (actual.empty()) return {};
                if (selection.fields.size() == 1) return "auto = " + actual;
                if (i) rendered += '\n';
                rendered += ref.fieldKey(hover.session.names.text(binding.name->symbol)) + " = " + actual;
            }
            if (count < selection.fields.size()) rendered += "\n... and " + std::to_string(selection.fields.size() - count) + " more";
            return rendered;
        }

        inline std::string value(Frontend::FileID file, Frontend::TypeOrExpr operand) const {
            const auto& ast = hover.session.index->files.at(file)->ast;
            const auto* expr = std::get_if<Frontend::ExprID>(&operand);
            return hover.declarations.defaultPreview(expr ? ast.exprs[expr->index].source
                : ast.types[std::get<Frontend::TypeID>(operand).index].source);
        }

        template<typename Parameter>
        inline std::optional<Preview> parameter(const Parameter& param) const {
            if (!param.name || param.defaults.empty()) return {};
            const auto name = hover.session.names.text(param.name->symbol);
            if (HoverBuilder::characters(name) > hoverDisplayLimits.conditionValueCharacters) return {};
            const auto file = param.at.source.file;
            const auto count = std::min(param.defaults.size(), hoverDisplayLimits.packElements);
            std::string text;
            for (std::size_t i = 0; i < count; ++i) {
                const auto item = value(file, param.defaults[i]);
                if (item.empty()) return {};
                if (i) text += ", ";
                text += item;
            }
            if (param.pack) text = "(pack " + text + (count < param.defaults.size() ? ", ...)" : ")");
            return Preview{std::move(text), {}, std::string(param.pack ? "Uses all default values of parameter pack "
                : "Uses the default value of parameter ") + Frontend::diagnosticCode(name) + "."};
        }

        inline std::optional<Preview> fields(const std::vector<Frontend::DeclarationRef>& refs) const {
            static constexpr std::string_view docs = "Uses the default value of each corresponding field.";
            std::string text;
            const auto count = std::min(refs.size(), hoverDisplayLimits.instanceLines - 3);
            for (std::size_t i = 0; i < count; ++i) {
                const auto& ref = refs[i];
                const auto& binding = field(ref);
                if (!binding.name || !binding.initializer) return {};
                const auto name = ref.fieldKey(hover.session.names.text(binding.name->symbol));
                const auto item = value(ref.file, *binding.initializer);
                if (item.empty()) return {};
                if (refs.size() == 1) {
                    if (HoverBuilder::characters(name) > hoverDisplayLimits.conditionValueCharacters) return {};
                    return Preview{item, {}, "Uses the default value of field " + Frontend::diagnosticCode(name) + "."};
                }
                const auto line = name + " = " + item;
                if (HoverBuilder::characters(text) + HoverBuilder::characters(line) + 45 > hoverDisplayLimits.instanceCharacters) {
                    if (text.empty()) return {};
                    text += "\n... and " + std::to_string(refs.size() - i) + " more";
                    return Preview{{}, std::move(text), std::string(docs)};
                }
                if (i) text += '\n';
                text += line;
            }
            if (count < refs.size()) text += "\n... and " + std::to_string(refs.size() - count) + " more";
            return Preview{{}, std::move(text), std::string(docs)};
        }

        inline std::optional<Preview> preview(const Selection& selection) const {
            if (const auto* param = std::get_if<Frontend::ProgramTypes::RuntimeDefault>(&selection)) return parameter(*param->parameter);
            if (const auto* param = std::get_if<Frontend::ProgramTypes::ComptimeDefault>(&selection)) return parameter(*param->parameter);
            return fields(std::get<Frontend::ProgramTypes::FieldsDefault>(selection).fields);
        }
    };
} // namespace AOO::LSP