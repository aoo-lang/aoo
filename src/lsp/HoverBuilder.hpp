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
        const unsigned pointerBits;

        struct Fact {
            ID type;
            const FunctionInstance* instance;
        };

        struct Call {
            const FunctionInstance* callee;
            const FunctionInstance* caller;
        };

        std::map<Site, std::vector<Fact>> bindings;

        using Binding = Declarations::ImportBinding;
        std::map<std::size_t, Binding> visibleBindings;
        std::map<std::size_t, SourceRange> namedParameters;

        inline std::string builtinTypeDocumentation(std::string_view name) const {
            static constexpr std::pair<std::string_view, std::string_view> descriptions[] = {
                {"u8", "An unsigned 8-bit integer ranging from 0 to 255."},
                {"u16", "An unsigned 16-bit integer ranging from 0 to 65,535."},
                {"u32", "An unsigned 32-bit integer ranging from 0 to 4,294,967,295."},
                {"u64", "An unsigned 64-bit integer ranging from 0 to 18,446,744,073,709,551,615."},
                {"i8", "A signed 8-bit integer ranging from -128 to 127."},
                {"i16", "A signed 16-bit integer ranging from -32,768 to 32,767."},
                {"i32", "A signed 32-bit integer ranging from -2,147,483,648 to 2,147,483,647."},
                {"i64", "A signed 64-bit integer ranging from -9,223,372,036,854,775,808 to 9,223,372,036,854,775,807."},
                {"f32", "A 32-bit IEEE 754 single-precision floating-point number."},
                {"f64", "A 64-bit IEEE 754 double-precision floating-point number."},
                {"bool", "A 1-byte Boolean type with the values `true` and `false`."},
                {"void", "A 0-byte type with no values."},
                {"^", "The ear of a manul that has gone into hiding and will not come back. A function with this return type never returns."},
                {"auto", "The type is inferred from context."}
            };
            if (name == "usize" || name == "isize") {
                std::string docs = name == "usize" ? "An unsigned" : "A signed";
                docs += ", pointer-sized integer used for sizes, lengths and indexes.";
                if (pointerBits) docs += " " + std::to_string(pointerBits) + " bits on the current target.";
                return docs;
            }
            for (const auto& [spelling, description] : descriptions)
                if (name == spelling) return std::string(description);
            return {};
        }

        inline std::string modulePrefix(FileID file) const {
            auto scope = session.graph.files.find(file);
            if (scope == session.graph.files.end()) return {};
            std::string prefix;
            auto id = std::optional{scope->second.module};
            while (id) {
                const auto& module = session.graph.modules[id->index];
                if (module.name) prefix.insert(0, std::string(session.names.text(*module.name)) + ":");
                id = module.parent;
            }
            return prefix;
        }

        inline HoverBuilder(const Declarations& declarations, SourceLocations& locations, Navigation& result, unsigned pointerBits) :
            declarations(declarations), session(declarations.session), locations(locations), result(result), pointerBits(pointerBits) {
            auto collect = [&](const auto& entries, const FunctionInstance* instance) {
                for (const auto& entry : entries)
                    bindings[{entry.site.file, entry.site.begin}].push_back({entry.type, instance});
            };
            for (const auto& [file, types] : session.types.files) collect(types.declarations, nullptr);
            for (const auto& instance : session.types.instances) {
                collect(instance.declarations, &instance);
                for (const auto& [path, expansion] : instance.expansions) collect(expansion.declarations, &instance);
            }
        }

        inline bool complete(ID id) const {
            if (id.index <= TypeTable::inferred.index) return false;
            if (session.types.table.abbreviated(id)) return true;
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
            const auto& table = session.types.table;
            if (table.abbreviated(id)) return table.spelling(id);
            if (!complete(id)) return {};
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
                if ((shape.form == TypeForm::Nominal || shape.form == TypeForm::Trait) && shape.declaration && shape.name.contains(':')) {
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

        inline std::string packElement(ID id) const {
            const auto& table = session.types.table;
            const auto& value = table[id];
            if (value.form != TypeForm::ValueArgument) return spelling(id);
            const auto& type = table[value.parts.front()];
            if (type.form != TypeForm::Array || !type.length || *type.length > 60 || value.elements.size() != *type.length || type.parts.front() == TypeTable::deferred
                || table[type.parts.front()].name != "u8") return spelling(id);
            static constexpr std::string_view hex = "0123456789abcdef";
            std::string quoted = "\"";
            for (std::size_t i = 0; i < *type.length; ++i) {
                const auto& unit = table[value.elements.at(i)];
                if (!unit.bits || *unit.bits > 255) return spelling(id);
                const auto byte = static_cast<unsigned char>(*unit.bits);
                if (byte == '"' || byte == '\\') quoted += '\\';
                if (byte >= ' ' && byte <= '~') quoted += static_cast<char>(byte);
                else {
                    quoted += "\\x";
                    quoted += hex[byte >> 4];
                    quoted += hex[byte & 15];
                }
            }
            return quoted + '"';
        }

        inline std::string argumentSpelling(ID id) const {
            const auto& arg = session.types.table[id];
            if (arg.form != TypeForm::Pack) return spelling(id);
            constexpr std::size_t maxElements = 8;
            std::string text = "(pack";
            for (std::size_t i = 0; i < std::min(arg.parts.size(), maxElements); ++i) {
                const auto element = packElement(arg.parts[i]);
                if (element.empty()) return {};
                text += i == 0 ? " " : ", ";
                text += element;
            }
            if (arg.parts.size() > maxElements) text += ", ... " + std::to_string(arg.parts.size() - maxElements) + " more";
            return text + ')';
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
                    auto value = argumentSpelling(args[args.size() - params.size() + i]);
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
            const auto* entry = called ? called : declarations.find(DeclarationRef{instance.source.file, instance.declaration});
            append(entry, instance.arguments);
            if (entry && entry->runtime) {
                const auto& params = entry->runtime->items;
                for (std::size_t i = 0; i < params.size(); ++i) {
                    const auto& param = params[i];
                    if (!param.pack || !param.name || !param.type) continue;
                    const auto& signature = session.types.table[instance.signature];
                    const auto& slots = instance.parameterSlots;
                    if (slots.size() + 1 != signature.parts.size()) continue;
                    std::optional<ID> element;
                    std::size_t count = 0;
                    bool homogeneous = true;
                    for (std::size_t j = 0; j < slots.size(); ++j) if (slots[j] == i) {
                        const auto type = session.types.table.valueType(signature.parts[j + 1]);
                        if (element && *element != type) homogeneous = false;
                        element = type;
                        ++count;
                    }
                    if (homogeneous) result.emplace_back(declarations.text(param.name->at.source) + ":len", std::to_string(count));
                }
            }
            return result;
        }

        struct Context {
            Arguments supplied;
            std::string inferred;
        };

        struct Results {
            using Row = std::pair<std::string, const FunctionInstance*>;
            std::vector<std::pair<std::string, std::vector<Row>>> groups;
            bool uncertain = false;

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
                const bool annotate = !same || (results.uncertain && rows.size() == 1);
                std::set<std::string> seen;
                for (const auto& [value, instance] : rows) {
                    auto line = name.empty() ? value : name + " = " + value;
                    if (annotate && instance) {
                        std::string context;
                        for (const auto& [key, arg] : arguments(*instance)) {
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
            if (target && target->alias)
                results.add(declarations.text(use->range), spelling(fact.type), fact.instance);
        }

        inline Navigation::Hover describe(SourceRange at, const Entry& entry, ID type, const std::vector<Call>& calls = {}, const Context& context = {}) const {
            Results results;
            if (entry.alias) {
                if (const auto file = session.types.files.find(at.file); file != session.types.files.end()) {
                    const auto& applications = file->second.aliasApplications;
                    if (const auto used = applications.find(at.begin); used != applications.end())
                        for (auto applied : used->second) results.add(declarations.text(at), spelling(applied), nullptr);
                }
            }
            // The spelling at the reference takes precedence over individual
            // specializations, including an identity substitution such as T = T.
            for (const auto& [name, value] : context.supplied) results.add(name, value, nullptr);
            for (auto [callee, caller] : calls) {
                for (auto [name, value] : arguments(*callee, &entry)) {
                    if (std::ranges::any_of(context.supplied, [&](const auto& item) { return item.first == name; })) continue;
                    results.add(std::move(name), std::move(value), caller);
                    if (caller) results.uncertain = true;
                }
            }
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
            if (!context.inferred.empty()) results.add("auto", context.inferred, nullptr);
            else if (!entry.comptime && (entry.type || entry.inferred)) {
                auto add = [&](Fact fact) {
                    if (!complete(fact.type)) return;
                    if (entry.inferred) results.add("auto", spelling(session.types.table.valueType(fact.type)), fact.instance);
                    else resolve(results, entry.name.file, *entry.type, fact);
                    if (fact.instance) results.uncertain = true;
                };
                const auto found = bindings.find({entry.name.file, entry.name.begin});
                if (found != bindings.end())
                    for (auto fact : found->second) add(fact);
                else add({type, nullptr});
            }
            auto code = entry.exported + entry.signature;
            if (auto param = namedParameters.find(at.begin); param != namedParameters.end())
                code = "(parameter) " + declarations.text(param->second);
            auto prototype = entry.prototype.empty() ? std::string{} : "(C) " + entry.prototype;
            if (auto location = visibleBindings.find(at.begin); location != visibleBindings.end()) {
                const auto& binding = location->second;
                const auto local = declarations.text(at);
                const auto label = binding.alias ? "(alias = " + binding.original + ") " : binding.reexport ? "export " : "import ";
                if (entry.kind == SymbolKind::Namespace) {
                    const auto origin = entry.signature.substr(std::string_view("module ").size());
                    code = binding.alias || local != declarations.text(entry.name)
                        ? "(alias = " + origin + ") module " + local : label + entry.signature;
                }
                else if (entry.signatureName && !entry.nativeOnly) {
                    const auto offset = *entry.signatureName;
                    auto name = declarations.text(entry.name);
                    if (entry.signature.compare(offset, name.size(), name) != 0 && !prototype.empty() && name.starts_with('#'))
                        name.erase(0, 1);
                    if (entry.signature.compare(offset, name.size(), name) == 0) {
                        auto signature = entry.signature;
                        if (!prototype.empty()) {
                            signature.replace(offset, name.size(), local);
                            code = label + signature;
                        }
                        else {
                            const auto origin = modulePrefix(entry.name.file) + name;
                            const bool alias = binding.alias || local != name;
                            signature.replace(offset, name.size(), alias ? local : origin);
                            code = (alias ? "(alias = " + origin + ") " : label) + signature;
                        }
                    }
                }
                else if (entry.nativeOnly) code = label + local;
            }
            auto details = format(results);
            if (entry.type && at.file == entry.name.file && at.begin == entry.name.begin) {
                const auto source = session.index->files.at(at.file)->ast.types[entry.type->index].source;
                const auto first = std::ranges::lower_bound(result.tokens, source.begin, {}, &SourceRange::begin);
                for (auto token = first; token != result.tokens.end() && token->end <= source.end; ++token) {
                    if (declarations.text(*token) != "auto") continue;
                    for (const auto& group : results.groups)
                        if (group.first == "auto") result.hovers.insert_or_assign(token->begin, Navigation::Hover{*token, format({{group}, results.uncertain}), {}});
                }
            }
            return {at, std::move(code), documentation(entry.documentation.value_or(entry.name)), std::move(prototype), std::move(details)};
        }
    };
} // namespace AOO::LSP