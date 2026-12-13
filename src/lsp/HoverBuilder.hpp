#pragma once

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Declarations.hpp"

namespace AOO::LSP {
    struct HoverBuilder {
        using Entry = Declarations::Entry;
        using Site = Declarations::Site;
        using ID = SemanticTypeID;
        using Arguments = std::vector<std::pair<std::string, std::string>>;

        const Declarations& declarations;
        const Boot::AnalysisSession& session;
        SourceLocations& locations;
        Navigation& result;

        struct Fact {
            ID type;
            const FunctionInstance* instance;
        };

        struct Call {
            const FunctionInstance* callee;
            const FunctionInstance* caller;
        };

        std::map<Site, std::vector<Fact>> bindings;

        inline HoverBuilder(const Declarations& declarations, SourceLocations& locations, Navigation& result) :
            declarations(declarations), session(declarations.session), locations(locations), result(result) {
            auto collect = [&](const auto& entries, const FunctionInstance* instance) {
                for (const auto& entry : entries)
                    bindings[{entry.site.file, entry.site.begin}].push_back({entry.type, instance});
            };
            for (const auto& [file, types] : session.types.files) collect(types.declarations, nullptr);
            for (const auto& instance : session.types.instances) collect(instance.declarations, &instance);
        }

        inline bool complete(ID id) const {
            if (id.index <= TypeTable::inferred.index) return false;
            const auto& type = session.types.table[id];
            if (type.form == TypeForm::Parameter || type.form == TypeForm::ValueParameter) return false;
            if (type.form == TypeForm::Array && !type.length && !type.lengthParameter) return false;
            if (type.lengthParameter && !complete(*type.lengthParameter)) return false;
            for (auto part : type.parts)
                if (!complete(part)) return false;
            for (auto capture : type.captures)
                if (!complete(capture)) return false;
            for (const auto& [end, element] : type.elements.runs)
                if (!complete(element)) return false;
            return true;
        }

        inline std::string spelling(ID id) const {
            if (!complete(id)) return {};
            const auto& table = session.types.table;
            const auto& type = table[id];
            auto text = table.spelling(id);
            if (type.form == TypeForm::ValueArgument && type.bits) {
                const auto& name = table[type.parts.front()].name;
                if ((name.starts_with('u') || name.starts_with('i')) && text.ends_with(name)) text.resize(text.size() - name.size());
            }
            // Strip the module prefix only when the unqualified name in this
            // document denotes that type. C translation units have private names.
            auto shorten = [&](auto&& self, ID part) -> void {
                const auto& shape = table[part];
                if (shape.form == TypeForm::Nominal && shape.declaration && shape.name.contains(':')) {
                    const auto [file, decl] = *shape.declaration;
                    const auto shortName = shape.name.substr(shape.name.rfind(':') + 1);
                    const auto& scope = session.graph.files.at(result.source.id());
                    const auto& module = session.graph.modules[scope.module.index];
                    const auto visible = [&](const auto& items) {
                        auto symbol = session.names.find(shortName);
                        if (!symbol) return false;
                        auto it = items.find(*symbol);
                        return it != items.end() && it->second == ModuleBinding{DeclarationRef{file, DeclID{decl}}};
                    };
                    if (session.imports.translatedFiles.contains(file) || visible(scope.imports) || visible(module.names)) {
                        for (auto pos = text.find(shape.name); pos != std::string::npos; pos = text.find(shape.name, pos))
                            text.replace(pos, shape.name.size(), shortName);
                    }
                }
                for (auto child : shape.parts) self(self, child);
            };
            shorten(shorten, id);
            return text;
        }

        inline std::string documentation(SourceRange at) const {
            const auto& docs = session.documentation;
            const auto found = docs.paragraphs.find(docs.key(at));
            if (found == docs.paragraphs.end()) return {};
            std::string value;
            for (const auto& paragraph : found->second) {
                if (!value.empty()) value += "\n\n";
                const auto& text = paragraph.markdown;
                std::size_t pos = 0;
                for (const auto& link : paragraph.links) {
                    value.append(text, pos, link.begin - pos);
                    auto code = text.substr(link.begin + 1, link.end - link.begin - 2);
                    if (!result.markdown) value += code.substr(1, code.size() - 2);
                    else if (link.target && (session.sources.file(link.target->file).path() != "<literal-code>" || locations.primary.starts_with("untitled:"))) {
                        auto dest = locations.location(*link.target, true);
                        const auto line = dest.range.getObject("start")->getInteger("line").value_or(0) + 1;
                        value += "[" + code + "](" + dest.uri + "#L" + std::to_string(line) + ")";
                    }
                    else value += code;
                    pos = link.end;
                }
                value.append(text, pos);
            }
            return value;
        }

        inline Arguments arguments(const FunctionInstance& instance, const Entry* called = nullptr) const {
            Arguments result;
            auto append = [&](const Entry* entry, const std::vector<ID>& args) {
                if (!entry || !entry->comptime) return;
                const auto& params = entry->comptime->items;
                if (args.size() < params.size()) return;
                for (std::size_t i = 0; i < params.size(); ++i) {
                    if (!params[i].name) continue;
                    auto value = spelling(args[args.size() - params.size() + i]);
                    if (!value.empty()) result.emplace_back(declarations.text(params[i].name->at.source), std::move(value));
                }
            };
            if (instance.owner) {
                const auto& owner = session.types.table[*instance.owner];
                if (owner.declaration) {
                    auto [file, decl] = *owner.declaration;
                    append(declarations.find(DeclarationRef{file, DeclID{decl}}), owner.parts);
                }
            }
            append(called ? called : declarations.find(DeclarationRef{instance.source.file, instance.declaration}), instance.arguments);
            return result;
        }

        struct Results {
            using Row = std::pair<std::string, const FunctionInstance*>;
            std::vector<std::pair<std::string, std::vector<Row>>> groups;

            inline void add(std::string name, std::string value, const FunctionInstance* instance) {
                if (value.empty() || name == value) return;
                auto it = std::ranges::find_if(groups, [&](const auto& group) { return group.first == name; });
                if (it == groups.end()) it = groups.emplace(groups.end(), std::move(name), std::vector<Row>{});
                auto& rows = it->second;
                if (rows.empty() || rows.back() != Row{value, instance}) rows.emplace_back(std::move(value), instance);
            }
        };

        inline std::string format(const Results& results) const {
            std::string text;
            for (const auto& [name, rows] : results.groups) {
                const bool same = std::ranges::all_of(rows, [&](const auto& row) { return row.first == rows.front().first; });
                std::map<const FunctionInstance*, Arguments> contexts;
                std::map<std::string, std::set<std::string>> values;
                if (!same) {
                    for (const auto& [value, instance] : rows) {
                        if (!instance || contexts.contains(instance)) continue;
                        contexts[instance] = arguments(*instance);
                        for (const auto& [key, arg] : contexts.at(instance)) values[key].insert(arg);
                    }
                }
                std::set<std::string> seen;
                for (const auto& [value, instance] : rows) {
                    auto line = name + " = " + value;
                    if (!same && instance) {
                        std::string context;
                        for (const auto& [key, arg] : contexts.at(instance)) {
                            if (values.at(key).size() < 2 || (key == name && arg == value)) continue;
                            if (!context.empty()) context += ", ";
                            context += key + " = " + arg;
                        }
                        if (!context.empty()) line += " (" + context + ")";
                    }
                    if (seen.insert(line).second && seen.size() <= 5) {
                        if (!text.empty()) text += '\n';
                        text += line;
                    }
                    if (same) break;
                }
                if (seen.size() > 5) text += "\n... and " + std::to_string(seen.size() - 5) + " more";
            }
            return text;
        }

        inline void resolve(Results& results, FileID file, TypeOrExpr syntax, Fact fact) const {
            const auto& ast = session.index->files.at(file)->ast;
            const auto& table = session.types.table;
            const auto& shape = table[fact.type];
            if (const auto* id = std::get_if<TypeID>(&syntax)) {
                const auto& node = ast.types[id->index];
                if (const auto* group = std::get_if<GroupType>(&node.syntax))
                    return resolve(results, file, group->type, fact);
                if (const auto* qualifier = std::get_if<QualifierType>(&node.syntax)) {
                    if (shape.form == TypeForm::Mutable || shape.form == TypeForm::Pointer || shape.form == TypeForm::Nullable)
                        fact.type = shape.parts.front();
                    return resolve(results, file, qualifier->type, fact);
                }
                if (const auto* array = std::get_if<ArrayType>(&node.syntax); array && shape.form == TypeForm::Array) {
                    resolve(results, file, array->element, {shape.parts.front(), fact.instance});
                    if (array->inferLength && shape.length) results.add("auto", std::to_string(*shape.length), fact.instance);
                    else if (array->length && shape.length) {
                        const auto* use = declarations.primary(file, *array->length);
                        if (use && use->target.kind == "comptime-parameter")
                            results.add(declarations.text(use->range), std::to_string(*shape.length), fact.instance);
                    }
                    return;
                }
                if (const auto* slice = std::get_if<SliceType>(&node.syntax); slice && shape.form == TypeForm::Slice)
                    return resolve(results, file, slice->element, {shape.parts.front(), fact.instance});
                if (declarations.text(node.source) == "auto") {
                    results.add("auto", spelling(fact.type), fact.instance);
                    return;
                }
            }
            const auto* use = declarations.primary(file, syntax);
            if (!use) return;
            const auto* target = declarations.find(use->target);
            if (target && (target->alias || target->kind == SymbolKind::TypeParameter))
                results.add(declarations.text(use->range), spelling(fact.type), fact.instance);
        }

        inline Navigation::Hover describe(SourceRange at, const Entry& entry, ID type, const std::vector<Call>& calls = {}) const {
            Results results;
            for (auto [callee, caller] : calls)
                for (auto [name, value] : arguments(*callee, &entry)) results.add(std::move(name), std::move(value), caller);
            const bool parameter = entry.kind == SymbolKind::TypeParameter || entry.valueParameter;
            if (entry.runtime && !session.imports.translatedFiles.contains(entry.name.file)) {
                const auto& signature = session.types.table[type];
                if ((signature.form == TypeForm::Closure || signature.form == TypeForm::Function)
                    && signature.parts.size() == entry.runtime->items.size() + 1) {
                    if (entry.result) resolve(results, entry.name.file, *entry.result, {signature.parts.front(), nullptr});
                    for (std::size_t i = 0; i < entry.runtime->items.size(); ++i) {
                        const auto& param = entry.runtime->items[i];
                        if (param.type) resolve(results, entry.name.file, *param.type, {signature.parts[i + 1], nullptr});
                    }
                }
            }
            if (!entry.comptime && (entry.type || entry.inferred || parameter)) {
                auto add = [&](Fact fact) {
                    if (!complete(fact.type)) return;
                    if (entry.inferred) results.add("auto", spelling(session.types.table.valueType(fact.type)), fact.instance);
                    else if (parameter) {
                        if (fact.instance) results.add(declarations.text(entry.name), spelling(fact.type), fact.instance);
                    }
                    else resolve(results, entry.name.file, *entry.type, fact);
                };
                const auto found = bindings.find({entry.name.file, entry.name.begin});
                if (found != bindings.end())
                    for (auto fact : found->second) add(fact);
                else add({type, nullptr});
            }
            auto code = entry.signature;
            if (auto lines = format(results); !lines.empty()) code += "\n" + lines;
            if (entry.type && at.file == entry.name.file && at.begin == entry.name.begin) {
                const auto source = session.index->files.at(at.file)->ast.types[entry.type->index].source;
                const auto first = std::ranges::lower_bound(result.tokens, source.begin, {}, &SourceRange::begin);
                for (auto token = first; token != result.tokens.end() && token->end <= source.end; ++token) {
                    if (declarations.text(*token) != "auto") continue;
                    for (const auto& group : results.groups)
                        if (group.first == "auto") result.hovers.try_emplace(token->begin, Navigation::Hover{*token, format({{group}}), {}});
                }
            }
            return {at, std::move(code), documentation(entry.documentation.value_or(entry.name))};
        }
    };
} // namespace AOO::LSP