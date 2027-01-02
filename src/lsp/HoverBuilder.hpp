#pragma once

#include "MemoryLayouts.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Declarations.hpp"
#include "TypeAliasArguments.hpp"

namespace AOO::LSP {
    struct HoverDisplayLimits {
        std::size_t instanceGroups = 5; // Groups per hover
        std::size_t instanceLines = 12;  // Logical lines, including blank lines
        std::size_t instanceCharacters = 1000; // Unicode scalar values, including newlines
        std::size_t conditionValueCharacters = 80; // Per condition operand
        std::size_t packElements = 8; // Per pack preview

        constexpr bool fits(std::size_t groups, std::size_t lines, std::size_t characters) const {
            return groups <= instanceGroups && lines <= instanceLines && characters <= instanceCharacters;
        }
    };

    inline constexpr HoverDisplayLimits hoverDisplayLimits{};
    static_assert(HoverDisplayLimits{1, 2, 8}.fits(1, 2, 8));
    static_assert(!HoverDisplayLimits{1, 2, 8}.fits(2, 2, 8) && !HoverDisplayLimits{1, 2, 8}.fits(1, 3, 8)
        && !HoverDisplayLimits{1, 2, 8}.fits(1, 2, 9));

    struct HoverBuilder {
        using Entry = Declarations::Entry;
        using Site = Declarations::Site;
        using ID = Frontend::SemanticTypeID;
        using Arguments = std::vector<std::pair<std::string, std::string>>;

        const Declarations& declarations;
        const Boot::AnalysisSession& session;
        SourceLocations& locations;
        Navigation& result;
        const unsigned pointerBits;
        mutable MemoryLayouts layouts{session};

        struct Fact {
            ID type;
            const Frontend::FunctionInstance* instance;
        };

        struct Call {
            const Frontend::FunctionInstance* callee;
            const Frontend::FunctionInstance* caller;
            const std::vector<Frontend::ValueSpelling>* spellings = nullptr;
        };

        std::map<Site, std::vector<Fact>> bindings;
        std::map<Site, std::vector<Fact>> aliasSignatureFacts;

        using Binding = Declarations::ImportBinding;
        std::map<std::size_t, Binding> visibleBindings;
        std::map<std::size_t, Frontend::SourceRange> namedParameters;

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

        inline std::string builtinTypeWithLayout(std::string_view name) const {
            auto docs = builtinTypeDocumentation(name);
            if (!session.types.layoutTypes.empty())
                if (const auto id = layouts.primitive(name)) {
                    const MemoryLayouts::IDs types{*id};
                    if (const auto summary = layouts.summary(&types); !summary.empty()) {
                        if (!docs.empty()) docs += "\n\n";
                        docs += summary;
                    }
                }
            return docs;
        }

        inline std::string modulePrefix(Frontend::FileID file) const {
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
            auto collect = [&](const auto& entries, const Frontend::FunctionInstance* instance) {
                for (const auto& entry : entries)
                    bindings[{entry.site.file, entry.site.begin}].push_back({entry.type, instance});
            };
            for (const auto& [file, types] : session.types.files) collect(types.declarations, nullptr);
            for (const auto& instance : session.types.instances) {
                collect(instance.declarations, &instance);
                for (const auto& [path, expansion] : instance.expansions) collect(expansion.declarations, &instance);
                const auto file = instance.source.file;
                const auto* entry = declarations.find(Frontend::DeclarationRef{file, instance.declaration});
                if (!entry || !entry->runtime) continue;
                const auto& signature = session.types.table[instance.signature];
                if (signature.form != Frontend::TypeForm::Closure && signature.form != Frontend::TypeForm::Function) continue;
                const auto noteAlias = [&](const AliasApplication& alias, Fact fact) {
                    aliasSignatureFacts[{alias.name.file, alias.name.begin}].push_back(fact);
                };
                if (entry->result) resolve(nullptr, file, *entry->result, {signature.parts.front(), &instance}, noteAlias);
                const auto& params = entry->runtime->items;
                if (signature.parts.size() != params.size() + 1) continue;
                for (std::size_t i = 0; i < params.size(); ++i)
                    if (params[i].type && !params[i].pack) resolve(nullptr, file, *params[i].type, {signature.parts[i + 1], &instance}, noteAlias);
            }
        }

        inline bool complete(ID id, const Frontend::TypeTable& table, bool symbolic = false) const {
            if (id.index <= Frontend::TypeTable::inferred.index) return false;
            if (table.abbreviated(id)) return !symbolic;
            const auto& type = table[id];
            if (type.form == Frontend::TypeForm::Parameter || type.form == Frontend::TypeForm::ValueParameter) return symbolic;
            if (type.form == Frontend::TypeForm::ValueExpression || type.form == Frontend::TypeForm::DependentType) return false;
            if (type.form == Frontend::TypeForm::Array && !type.length && !type.lengthParameter) return false;
            if (type.lengthParameter && !complete(*type.lengthParameter, table, symbolic)) return false;
            for (auto part : type.parts)
                if (!complete(part, table, symbolic)) return false;
            for (auto capture : type.captures)
                if (!complete(capture, table, symbolic)) return false;
            for (const auto& [end, element] : type.elements.runs)
                if (!complete(element, table, symbolic)) return false;
            return true;
        }

        inline bool complete(ID id) const { return complete(id, session.types.table); }

        inline std::string spelling(ID id, const Frontend::TypeTable& table, bool symbolic, const Frontend::ValueSpelling* source = nullptr) const {
            if (table.abbreviated(id)) return symbolic ? std::string{} : table.spelling(id);
            if (!complete(id, table, symbolic)) return {};
            const auto& type = table[id];
            const auto name = type.form == Frontend::TypeForm::ValueArgument && type.bits ? std::string_view(table[type.parts.front()].name) : std::string_view{};
            auto text = table.spelling(id, name.starts_with('u') || name.starts_with('i'), source);
            // Strip the module prefix only when the unqualified name in this
            // document denotes that type. C translation units have private names.
            auto shorten = [&](auto&& self, ID part) -> void {
                if (table.abbreviated(part)) return;
                const auto& shape = table[part];
                if ((shape.form == Frontend::TypeForm::Nominal || shape.form == Frontend::TypeForm::Trait) && shape.declaration && shape.name.contains(':')) {
                    const auto [file, decl] = *shape.declaration;
                    const auto shortName = shape.name.substr(shape.name.rfind(':') + 1);
                    const auto& scope = session.graph.files.at(result.source.id());
                    const auto visible = [&](const auto& items) {
                        auto symbol = session.names.find(shortName);
                        if (!symbol) return false;
                        auto it = items.find(*symbol);
                        return it != items.end() && it->second == Frontend::ModuleBinding{Frontend::DeclarationRef{file, Frontend::DeclID{decl}}};
                    };
                    if (session.imports.translatedFiles.contains(file) || visible(scope.imports) || visible(scope.names)) {
                        for (auto pos = text.find(shape.name); pos != std::string::npos; pos = text.find(shape.name, pos))
                            text.replace(pos, shape.name.size(), shortName);
                    }
                }
                for (auto child : shape.parts) self(self, child);
            };
            shorten(shorten, id);
            return text;
        }

        inline std::string spelling(ID id, const Frontend::ValueSpelling* source = nullptr) const {
            return spelling(id, session.types.table, false, source);
        }

        inline std::string argumentSpelling(ID id, const Frontend::ValueSpelling* source = nullptr) const {
            const auto& arg = session.types.table[id];
            if (arg.form != Frontend::TypeForm::Pack) return spelling(id, source);
            const auto maxElements = hoverDisplayLimits.packElements;
            std::string text = "(pack";
            for (std::size_t i = 0; i < std::min(arg.parts.size(), maxElements); ++i) {
                const auto element = spelling(arg.parts[i], source && i < source->elements.size() ? &source->elements[i] : nullptr);
                if (element.empty()) return {};
                text += i == 0 ? " " : ", ";
                text += element;
            }
            if (arg.parts.size() > maxElements) text += ", ... " + std::to_string(arg.parts.size() - maxElements) + " more";
            return text + ')';
        }

        inline std::string documentation(Frontend::SourceRange at) const {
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

        static inline std::size_t characters(std::string_view text) {
            std::size_t count = 0;
            for (std::size_t offset = 0; offset < text.size(); ++count)
                offset += Frontend::decodeUTF8(text, offset).width;
            return count;
        }

        inline std::string conditionValue(ID id, const HoverDisplayLimits& limits) const {
            const auto& table = session.types.table;
            const auto& value = table[id];
            const auto fit = [&](const std::string& text) { return characters(text) <= limits.conditionValueCharacters; };
            if (value.form == Frontend::TypeForm::Pack) {
                std::string text = "(pack";
                std::size_t count = 0;
                for (auto part : value.parts) {
                    if (count >= limits.packElements) break;
                    auto element = conditionValue(part, limits);
                    if (element.empty()) break;
                    auto next = (count ? ", " : " ") + element;
                    if (!fit(text + next + (count + 1 < value.parts.size() ? ", ...)" : ")"))) break;
                    text += next;
                    ++count;
                }
                if (count < value.parts.size()) {
                    const auto last = conditionValue(value.parts.back(), limits);
                    // Keep the tail available to distinguish packs with a shared prefix.
                    if (limits.packElements && !last.empty()) {
                        std::string prefix = "(pack";
                        auto ending = " ..., " + last + ")";
                        if (fit(prefix + ending)) {
                            for (std::size_t i = 0; i + 1 < limits.packElements && i + 1 < value.parts.size(); ++i) {
                                const auto item = conditionValue(value.parts[i], limits);
                                const auto next = (i ? ", " : " ") + item;
                                auto tail = ", ..., " + last + ")";
                                if (item.empty() || !fit(prefix + next + tail)) break;
                                prefix += next;
                                ending = std::move(tail);
                            }
                            return prefix + ending;
                        }
                    }
                    text += count ? ", ..." : " ...";
                }
                return fit(text + ")") ? text + ")" : "";
            }
            std::string text;
            // Estimate the expanded size before rendering an aggregate. Keep its
            // type and edge values when the full value cannot fit.
            if (table.displaySize(id) <= limits.conditionValueCharacters) {
                text = spelling(id);
                if (!text.empty() && fit(text)) return text;
            }
            if (value.form == Frontend::TypeForm::ValueArgument && !value.parts.empty()
                && table[value.parts.front()].form == Frontend::TypeForm::Array) {
                const auto type = spelling(value.parts.front());
                if (!value.elements.runs.empty()) {
                    const auto first = conditionValue(value.elements.runs.front().second, limits);
                    const auto last = conditionValue(value.elements.runs.back().second, limits);
                    auto preview = type + " [" + first + ", ..., " + last + "]";
                    if (!first.empty() && !last.empty() && fit(preview)) return preview;
                }
                auto preview = type + " [...]";
                if (fit(preview)) return preview;
            }
            if (value.form == Frontend::TypeForm::Nominal || value.form == Frontend::TypeForm::Trait) {
                auto preview = value.name + "<...>";
                if (fit(preview)) return preview;
            }
            return {};
        }

        inline std::vector<std::pair<Frontend::SourceRange, ID>> implementationArguments(const Entry& entry, ID owner) const {
            using namespace Frontend;
            const auto file = entry.name.file;
            const auto& ast = session.index->files.at(file)->ast;
            const auto& table = session.types.table;
            const auto target = ast.types[entry.implementationTarget->index].source;
            std::size_t count = 0;
            for (auto it = declarations.sites.lower_bound({file, target.begin}); it != declarations.sites.end()
                && it->first.first == file && it->first.second < target.end; ++it) {
                if (it->second.implementationParameter) ++count;
            }
            if (count == 0) return {};
            std::vector<std::pair<SourceRange, ID>> bindings;
            const auto bind = [&](const ComptimeParameter& parameter, ID value) {
                if (parameter.name && complete(value)) bindings.emplace_back(parameter.name->at.source, value);
            };
            const auto walk = [&](this const auto& self, TypeOrExpr operand, ID value) -> void {
                const auto& shape = table[value];
                const ComptimeArgumentList* args = nullptr;
                if (const auto* id = std::get_if<TypeID>(&operand)) {
                    const auto& syntax = ast.types[id->index].syntax;
                    if (const auto* param = std::get_if<ImplementationParameterType>(&syntax)) return bind(param->parameter, value);
                    if (const auto* group = std::get_if<GroupType>(&syntax)) return self(group->type, value);
                    if (const auto* qual = std::get_if<QualifierType>(&syntax)) {
                        const auto op = session.names.text(qual->qualifier);
                        if ((op == "*" && shape.form == TypeForm::Pointer) || (op == "!" && shape.form == TypeForm::Mutable)
                            || (op == "?" && shape.form == TypeForm::Nullable)) self(qual->type, shape.parts.front());
                        else if (op == "!" && shape.form == TypeForm::Primitive && shape.name == "void") self(qual->type, value);
                        return;
                    }
                    if (const auto* slice = std::get_if<SliceType>(&syntax); slice && shape.form == TypeForm::Slice)
                        return self(slice->element, shape.parts.front());
                    if (const auto* array = std::get_if<ArrayType>(&syntax); array && shape.form == TypeForm::Array) {
                        self(array->element, shape.parts.front());
                        if (array->lengthParameter && shape.length) {
                            if (const auto sizeType = table.find({TypeForm::Primitive, "usize"})) {
                                SemanticType length{TypeForm::ValueArgument, {}, {*sizeType}};
                                length.bits = shape.length;
                                if (const auto id = table.find(length)) bind(*array->lengthParameter, *id);
                            }
                        }
                        return;
                    }
                    if (const auto* iterator = std::get_if<IteratorType>(&syntax); iterator && shape.form == TypeForm::Iterator) {
                        self(iterator->yielded, shape.parts[0]);
                        self(iterator->returned, shape.parts[1]);
                        return;
                    }
                    if (const auto* named = std::get_if<NamedType>(&syntax); named && named->arguments) args = &*named->arguments;
                    if (const auto* path = std::get_if<PathType>(&syntax); path && path->segment.arguments) args = &*path->segment.arguments;
                } else {
                    const auto& syntax = ast.exprs[std::get<ExprID>(operand).index].syntax;
                    if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) return self(wrapped->type, value);
                    if (const auto* group = std::get_if<GroupExpr>(&syntax)) return self(group->expression, value);
                    if (const auto* named = std::get_if<NameExpr>(&syntax); named && named->arguments) args = &*named->arguments;
                    if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.arguments) args = &*path->segment.arguments;
                }
                if (!args) return;
                const auto* use = declarations.primary(file, operand);
                const auto* ref = use && use->target.identity ? std::get_if<DeclarationRef>(&*use->target.identity) : nullptr;
                const auto* named = ref ? declarations.find(*ref) : nullptr;
                if (!named || !named->comptime || named->comptime->items.size() != args->items.size()) return;
                std::span<const ID> parts = shape.parts;
                std::optional<std::vector<ID>> alias;
                if (named->typeAlias) {
                    alias = typeAliasArguments(*ref, value, session.types);
                    if (!alias) return;
                    parts = *alias;
                } else if (shape.declaration != Site{ref->file, ref->declaration.index}) return;
                if (args->items.size() != parts.size()) return;
                // Only use positional arguments with matching slots.
                for (std::size_t i = 0; i < args->items.size(); ++i) {
                    const bool pack = named->comptime->items[i].pack;
                    if (const auto* param = std::get_if<ComptimeParameter>(&args->items[i])) {
                        if (param->pack != pack) return;
                    } else {
                        const auto& arg = std::get<ComptimeArgument>(args->items[i]);
                        if (arg.name || arg.expansion || arg.continuation || pack) return;
                    }
                }
                for (std::size_t i = 0; i < args->items.size(); ++i) {
                    if (const auto* param = std::get_if<ComptimeParameter>(&args->items[i])) bind(*param, parts[i]);
                    else if (const auto& arg = std::get<ComptimeArgument>(args->items[i]); arg.value) self(*arg.value, parts[i]);
                }
            };
            walk(*entry.implementationTarget, owner);
            if (bindings.size() != count) return {};
            return bindings;
        }

        inline Arguments arguments(const Frontend::FunctionInstance& instance, const Entry* called = nullptr, const std::vector<Frontend::ValueSpelling>* spellings = nullptr,
            const HoverDisplayLimits* limits = nullptr, const std::set<std::string>* dependencies = nullptr) const {
            Arguments result;
            std::map<Frontend::SourceRange, std::size_t> displayedPackLengths;
            auto appendArgument = [&](Frontend::SourceRange at, ID id, bool pack, const Frontend::ValueSpelling* source = nullptr,
                bool implementationParameter = false) {
                auto name = declarations.text(at);
                if (!implementationParameter && dependencies && !dependencies->contains(name)) return;
                auto value = limits ? conditionValue(id, *limits) : argumentSpelling(id, source);
                const auto& argument = session.types.table[id];
                if (pack && argument.form == Frontend::TypeForm::Pack && !value.empty() && !value.contains("..."))
                    displayedPackLengths.emplace(at, argument.parts.size());
                if (limits || !value.empty()) result.emplace_back(std::move(name), std::move(value));
            };
            auto append = [&](const Entry* entry, const std::vector<ID>& args, const std::vector<Frontend::ValueSpelling>* sources = nullptr) {
                if (!entry || !entry->comptime) return;
                const auto& params = entry->comptime->items;
                if (args.size() < params.size()) return;
                for (std::size_t i = 0; i < params.size(); ++i) {
                    if (!params[i].name) continue;
                    const auto slot = args.size() - params.size() + i;
                    appendArgument(params[i].name->at.source, args[slot], params[i].pack,
                        sources && slot < sources->size() ? &(*sources)[slot] : nullptr);
                }
            };
            const auto* implementation = declarations.find(Frontend::DeclarationRef{instance.source.file, instance.declaration});
            const auto* entry = called ? called : implementation;
            const bool traitCall = called && instance.traitRequirement && called == declarations.find(*instance.traitRequirement);
            const auto ownerID = traitCall ? instance.trait : instance.owner;
            if (ownerID) {
                const auto& owner = session.types.table[*ownerID];
                if (owner.declaration) {
                    auto [file, decl] = *owner.declaration;
                    append(declarations.find(Frontend::DeclarationRef{file, Frontend::DeclID{decl}}), owner.parts);
                } else if (!traitCall && implementation && implementation->implementationTarget) {
                    for (const auto& [at, id] : implementationArguments(*implementation, *ownerID))
                        appendArgument(at, id, session.types.table[id].form == Frontend::TypeForm::Pack, nullptr, true);
                }
            }
            append(entry, instance.arguments, spellings);
            if (entry && entry->runtime) {
                const auto& params = entry->runtime->items;
                for (std::size_t i = 0; i < params.size(); ++i) {
                    const auto& param = params[i];
                    if (!param.pack || !param.name || !param.type) continue;
                    const auto& signature = session.types.table[instance.signature];
                    const auto& slots = traitCall && entry != implementation ? instance.traitParameterSlots : instance.parameterSlots;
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
                    auto name = declarations.text(param.name->at.source) + ":len";
                    if (!homogeneous || (dependencies && !dependencies->contains(name))) continue;
                    if (!displayedPackLengths.empty()) {
                        // A complete participating pack also gives the runtime length.
                        // A compressed preview can still need the count.
                        const auto& names = session.resolved.at(entry->name.file);
                        if (const auto uses = names.expansionUses.find(param.at.source.begin); uses != names.expansionUses.end()
                            && std::ranges::any_of(uses->second, [&](std::size_t i) {
                                const auto& target = names.uses[i].target;
                                if (!target.binding) return false;
                                const auto length = displayedPackLengths.find(*target.binding);
                                return length != displayedPackLengths.end() && length->second == count;
                            })) continue;
                        const auto* type = declarations.primary(entry->name.file, *param.type);
                        if ((limits || traitCall) && type && type->target.kind == "pack" && type->target.binding
                            && type->range == session.index->files.at(entry->name.file)->ast.types[param.type->index].source) {
                            const auto length = displayedPackLengths.find(*type->target.binding);
                            if (length != displayedPackLengths.end() && length->second == count) continue;
                        }
                    }
                    result.emplace_back(std::move(name), std::to_string(count));
                }
            }
            return result;
        }

        struct AliasApplication {
            Frontend::SourceRange name;
            std::string written;
        };

        std::map<std::size_t, AliasApplication> aliasUses;

        struct Context {
            Arguments supplied;
            std::string inferred;
            std::optional<std::set<std::string>> dependencies;
            std::optional<AliasApplication> relatedAlias;
        };

        struct Results {
            using Row = std::pair<std::string, const Frontend::FunctionInstance*>;
            std::vector<std::pair<std::string, std::vector<Row>>> groups;
            std::optional<std::set<std::string>> dependencies{};
            std::vector<std::pair<std::string, std::string>> writtenCases{};

            inline void add(std::string name, std::string value, const Frontend::FunctionInstance* instance) {
                if (value.empty() || name == value) return;
                auto it = std::ranges::find_if(groups, [&](const auto& group) { return group.first == name; });
                if (it == groups.end()) it = groups.emplace(groups.end(), std::move(name), std::vector<Row>{});
                auto& rows = it->second;
                if (rows.empty() || rows.back() != Row{value, instance}) rows.emplace_back(std::move(value), instance);
            }
        };

        inline std::string format(const Results& results, const HoverDisplayLimits& limits = hoverDisplayLimits) const {
            std::string common;
            struct Case {
                const Frontend::FunctionInstance* instance;
                std::vector<std::string> lines;
                std::string condition;

                inline bool block() const {
                    return lines.size() > 1 || std::ranges::any_of(lines, [](const auto& line) { return line.contains('\n'); });
                }
            };
            std::vector<Case> cases;
            std::map<const Frontend::FunctionInstance*, std::size_t> index;
            auto append = [](std::string& text, const std::string& line, std::string_view separator = "\n") {
                if (!text.empty()) text += separator;
                text += line;
            };
            auto render = [&](const Case& item) {
                const auto when = item.condition.empty() ? std::string{} : "if (" + item.condition + ")";
                const bool block = item.block();
                std::string group = block ? when : "";
                for (const auto& line : item.lines) append(group, block || when.empty() ? line : line + " " + when);
                return group;
            };
            auto fits = [&](std::size_t groups, std::string_view display) {
                return limits.fits(groups, static_cast<std::size_t>(std::ranges::count(display, '\n') + (common.empty() ? 1 : 2)),
                    characters(display) + (common.empty() ? 0 : 2));
            };
            for (const auto& [name, rows] : results.groups) {
                std::set<std::string> staticLines;
                for (const auto& [value, instance] : rows) {
                    auto line = name.empty() ? value : name + " = " + value;
                    if (!instance) {
                        if (staticLines.emplace(line).second) append(common, line);
                        continue;
                    }
                    const auto [key, added] = index.try_emplace(instance, cases.size());
                    if (added) cases.push_back({instance, {}, {}});
                    auto& lines = cases[key->second].lines;
                    if (std::ranges::find(lines, line) == lines.end()) lines.push_back(std::move(line));
                }
            }
            auto describeCase = [&](Case& item, const std::set<std::string>* dependencies) {
                auto args = arguments(*item.instance, nullptr, nullptr, &limits, dependencies);
                item.condition.clear();
                for (const auto& [name, value] : args) {
                    if (value.empty()) { item.condition.clear(); break; }
                    append(item.condition, name + " = " + value, ", ");
                    if (item.condition.size() > 4 * limits.instanceCharacters) { item.condition.clear(); break; }
                }
                if (!item.condition.empty() && !fits(1, render(item))) item.condition.clear();
            };
            std::map<std::string, std::size_t> occurrences;
            for (auto& item : cases) {
                describeCase(item, results.dependencies ? &*results.dependencies : nullptr);
                ++occurrences[item.condition];
            }
            if (results.dependencies) {
                for (auto& item : cases) {
                    if (item.condition.empty() || occurrences.at(item.condition) > 1) describeCase(item, nullptr);
                }
                occurrences.clear();
                for (const auto& item : cases) ++occurrences[item.condition];
            }
            for (auto& item : cases)
                if (occurrences.at(item.condition) > 1) item.condition.clear();
            std::ranges::stable_sort(cases, {}, [](const Case& item) {
                return std::pair{item.condition.empty(), std::string_view(item.condition)};
            });
            std::set<std::vector<std::string>> unconditioned;
            std::erase_if(cases, [&](const Case& item) { return item.condition.empty() && !unconditioned.insert(item.lines).second; });
            for (const auto& [line, condition] : results.writtenCases)
                cases.push_back({nullptr, {line}, condition});
            std::string conditional;
            std::size_t shown = 0;
            const auto count = cases.size();
            auto omitted = [&](std::size_t n) { return "... and " + std::to_string(n) + " more"; };
            for (const auto& item : cases) {
                if (shown == limits.instanceGroups) break;
                auto proposed = conditional;
                append(proposed, render(item), item.block() ? "\n\n" : "\n");
                auto measured = proposed;
                if (shown + 1 < count) append(measured, omitted(count - shown - 1));
                if (!fits(shown + 1, measured)) continue;
                conditional = std::move(proposed);
                ++shown;
            }
            if (shown > 0 && shown < count) append(conditional, omitted(count - shown));
            if (!conditional.empty()) append(common, conditional, "\n\n");
            return common;
        }

        inline std::optional<AliasApplication> aliasApplication(Frontend::FileID file, Frontend::TypeOrExpr syntax) const {
            const auto& tree = session.index->files.at(file)->ast;
            const Frontend::ComptimeArgumentList* arguments = nullptr;
            Frontend::SourceRange source;
            for (;;) {
                if (const auto* id = std::get_if<Frontend::TypeID>(&syntax)) {
                    const auto& node = tree.types[id->index];
                    if (const auto* group = std::get_if<Frontend::GroupType>(&node.syntax)) {
                        syntax = group->type;
                        continue;
                    }
                    if (const auto* named = std::get_if<Frontend::NamedType>(&node.syntax); named && named->arguments) arguments = &*named->arguments;
                    if (const auto* path = std::get_if<Frontend::PathType>(&node.syntax); path && path->segment.arguments) arguments = &*path->segment.arguments;
                    source = node.source;
                }
                else {
                    const auto& node = tree.exprs[std::get<Frontend::ExprID>(syntax).index];
                    if (const auto* group = std::get_if<Frontend::GroupExpr>(&node.syntax)) {
                        syntax = group->expression;
                        continue;
                    }
                    if (const auto* wrapped = std::get_if<Frontend::TypeOperandExpr>(&node.syntax)) {
                        syntax = wrapped->type;
                        continue;
                    }
                    if (const auto* named = std::get_if<Frontend::NameExpr>(&node.syntax); named && named->arguments) arguments = &*named->arguments;
                    if (const auto* path = std::get_if<Frontend::PathExpr>(&node.syntax); path && path->segment.arguments) arguments = &*path->segment.arguments;
                    source = node.source;
                }
                break;
            }
            const auto* use = declarations.primary(file, syntax);
            const auto* target = use ? declarations.find(use->target) : nullptr;
            if (!target || !target->typeAlias) return {};
            const auto end = arguments ? arguments->at.source.end : use->range.end;
            if (source.begin > use->range.begin || end < use->range.end || end > source.end) return {};
            return AliasApplication{use->range, declarations.text({file, source.begin, end})};
        }

        struct AliasType {
            const Frontend::TypeTable& table;
            ID type;
        };

        inline std::optional<AliasType> definitionAlias(const AliasApplication& alias) const {
            const auto find = [&](const Frontend::ProgramTypes& types, const std::vector<std::size_t>* bodies) -> std::optional<AliasType> {
                const auto file = types.files.find(alias.name.file);
                if (file == types.files.end()) return {};
                const auto& applications = file->second.aliasApplications;
                const auto uses = applications.find(alias.name.begin);
                if (uses == applications.end()) return {};
                std::optional<ID> found;
                for (const auto& [type, instance] : uses->second) {
                    if (instance && (!bodies || std::ranges::find(*bodies, *instance) == bodies->end())) continue;
                    if (found && *found != type) return {};
                    found = type;
                }
                if (found && complete(*found, types.table, true)) return AliasType{types.table, *found};
                return {};
            };
            if (const auto& definitions = session.genericDefinitions)
                if (auto value = find(definitions->types, &definitions->bodies)) return value;
            return find(session.types, nullptr);
        }

        inline void addAlias(Results& results, const AliasApplication& alias, std::string_view alreadyWritten = {}, bool instances = true) const {
            const auto add = [&](const Frontend::TypeTable& table, ID type, const Frontend::FunctionInstance* instance) {
                auto value = spelling(type, table, instance == nullptr);
                const auto lines = 1 + std::ranges::count(alias.written, '\n') + std::ranges::count(value, '\n');
                if (!value.empty() && (instance || value != alreadyWritten)
                    && hoverDisplayLimits.fits(0, lines, characters(alias.written) + 3 + characters(value)))
                    results.add(alias.written, std::move(value), instance);
            };
            if (const auto value = definitionAlias(alias)) {
                add(value->table, value->type, nullptr);
                return;
            }
            if (!instances) return;
            const auto file = session.types.files.find(alias.name.file);
            if (file == session.types.files.end()) return;
            const auto& applications = file->second.aliasApplications;
            std::set<const Frontend::FunctionInstance*> recorded;
            if (const auto uses = applications.find(alias.name.begin); uses != applications.end()) {
                for (const auto& [type, instance] : uses->second) if (instance) {
                    const auto* observed = &session.types.instances[*instance];
                    recorded.insert(observed);
                    add(session.types.table, type, observed);
                }
            }
            if (const auto facts = aliasSignatureFacts.find({alias.name.file, alias.name.begin}); facts != aliasSignatureFacts.end())
                for (auto fact : facts->second)
                    if (!recorded.contains(fact.instance)) add(session.types.table, session.types.table.valueType(fact.type), fact.instance);
        }

        inline std::string bareAliasTarget(const Entry& entry, Frontend::FileID file) const {
            if (!entry.typeAlias || entry.comptime) return {};
            const auto* target = &entry;
            std::set<Frontend::SourceRange> visited;
            while (target->typeAlias && !target->comptime && visited.insert(target->name).second) {
                const auto& tree = session.index->files.at(target->name.file)->ast;
                auto id = target->typeAlias->target;
                while (const auto* group = std::get_if<Frontend::GroupType>(&tree.types[id.index].syntax)) id = group->type;
                const auto& syntax = tree.types[id.index].syntax;
                const auto* named = std::get_if<Frontend::NamedType>(&syntax);
                const auto* path = std::get_if<Frontend::PathType>(&syntax);
                if ((!named && !path) || (named && named->arguments) || (path && path->segment.arguments)) return {};
                const auto* use = declarations.primary(tree.file, id);
                target = use ? declarations.find(use->target) : nullptr;
                if (!target) return {};
            }
            if (!target->comptime) return {};
            auto signature = target->signature;
            const auto prefix = modulePrefix(target->name.file);
            if (target->signatureName && prefix != modulePrefix(file)) signature.insert(*target->signatureName, prefix);
            return signature;
        }

        inline void resolve(Results* results, Frontend::FileID file, Frontend::TypeOrExpr syntax, Fact fact, const auto& onAlias) const {
            const auto& ast = session.index->files.at(file)->ast;
            const auto& table = session.types.table;
            const auto& shape = table[fact.type];
            if (const auto* id = std::get_if<Frontend::TypeID>(&syntax)) {
                const auto& node = ast.types[id->index];
                if (const auto* group = std::get_if<Frontend::GroupType>(&node.syntax))
                    return resolve(results, file, group->type, fact, onAlias);
                if (const auto* qualifier = std::get_if<Frontend::QualifierType>(&node.syntax)) {
                    if (shape.form == Frontend::TypeForm::Mutable || shape.form == Frontend::TypeForm::Pointer || shape.form == Frontend::TypeForm::Nullable)
                        fact.type = shape.parts.front();
                    return resolve(results, file, qualifier->type, fact, onAlias);
                }
                if (const auto* array = std::get_if<Frontend::ArrayType>(&node.syntax); array && shape.form == Frontend::TypeForm::Array) {
                    resolve(results, file, array->element, {shape.parts.front(), fact.instance}, onAlias);
                    if (results && array->inferLength && shape.length) results->add("auto", std::to_string(*shape.length), fact.instance);
                    return;
                }
                if (const auto* slice = std::get_if<Frontend::SliceType>(&node.syntax); slice && shape.form == Frontend::TypeForm::Slice)
                    return resolve(results, file, slice->element, {shape.parts.front(), fact.instance}, onAlias);
                if (results && declarations.text(node.source) == "auto") {
                    results->add("auto", spelling(fact.type), fact.instance);
                    return;
                }
            }
            if (const auto alias = aliasApplication(file, syntax)) onAlias(*alias, fact);
        }

        inline std::string signature(const Entry& entry, ID type) const {
            auto code = entry.exported + entry.signature;
            if (!entry.implementedReceiver || !entry.runtime || entry.runtime->items.empty() || !entry.runtime->items.front().receiver) return code;
            const auto& table = session.types.table;
            const auto& callable = table[type];
            if (callable.form != Frontend::TypeForm::Closure || callable.parts.size() < 2) return code;
            const auto receiver = table.valueType(callable.parts[1]);
            if (table[receiver].form != Frontend::TypeForm::Closure) return code;
            const auto [begin, characters] = *entry.implementedReceiver;
            const auto actual = spelling(receiver);
            if (!actual.empty()) code.replace(entry.exported.size() + begin, characters, actual);
            return code;
        }

        inline Navigation::Hover describe(Frontend::SourceRange at, const Entry& entry, ID type, const std::vector<Call>& calls = {}, const Context& context = {}) const {
            Results results;
            results.dependencies = context.dependencies;
            // The spelling at the reference takes precedence over individual
            // specializations, including an identity substitution such as T = T.
            for (const auto& [name, value] : context.supplied) results.add(name, value, nullptr);
            for (auto [callee, caller, spellings] : calls) {
                for (auto [name, value] : arguments(*callee, &entry, spellings)) {
                    if (std::ranges::any_of(context.supplied, [&](const auto& item) { return item.first == name; })) continue;
                    results.add(std::move(name), std::move(value), caller);
                }
            }
            if (entry.runtime && !session.imports.translatedFiles.contains(entry.name.file)) {
                const auto resolveAlias = [&](const AliasApplication& alias, Fact) { addAlias(results, alias, {}, false); };
                const auto& signature = session.types.table[type];
                if ((signature.form == Frontend::TypeForm::Closure || signature.form == Frontend::TypeForm::Function)
                    && signature.parts.size() == entry.runtime->items.size() + 1) {
                    if (entry.result) resolve(&results, entry.name.file, *entry.result, {signature.parts.front(), nullptr}, resolveAlias);
                    for (std::size_t i = 0; i < entry.runtime->items.size(); ++i) {
                        const auto& param = entry.runtime->items[i];
                        if (param.type) resolve(&results, entry.name.file, *param.type, {signature.parts[i + 1], nullptr}, resolveAlias);
                    }
                }
            }
            if (!context.inferred.empty()) results.add("auto", context.inferred, nullptr);
            else if (!entry.comptime && (entry.type || entry.inferred)) {
                std::set<Frontend::SourceRange> aliasSites;
                const auto resolveAlias = [&](const AliasApplication& alias, Fact) {
                    if (aliasSites.insert(alias.name).second) addAlias(results, alias);
                };
                auto add = [&](Fact fact) {
                    if (entry.inferred) {
                        if (complete(fact.type)) results.add("auto", spelling(session.types.table.valueType(fact.type)), fact.instance);
                    }
                    else resolve(&results, entry.name.file, *entry.type, fact, resolveAlias);
                };
                const auto found = bindings.find({entry.name.file, entry.name.begin});
                if (found != bindings.end())
                    for (auto fact : found->second) add(fact);
                else add({type, nullptr});
            }
            auto code = signature(entry, type);
            if (auto param = namedParameters.find(at.begin); param != namedParameters.end())
                code = "(parameter) " + declarations.text(param->second);
            auto prototype = entry.prototype.empty() ? std::string{} : "(C) " + entry.prototype;
            if (auto location = visibleBindings.find(at.begin); location != visibleBindings.end()) {
                const auto& binding = location->second;
                const auto local = declarations.text(at);
                const auto label = binding.alias ? "(alias = " + binding.original + ") " : "import ";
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
            if (const auto alias = aliasUses.find(at.begin); alias != aliasUses.end()) {
                std::string rhs;
                if (entry.typeAlias && !entry.comptime && alias->second.written == declarations.text(at)) {
                    const auto& tree = session.index->files.at(entry.name.file)->ast;
                    rhs = declarations.text(tree.types[entry.typeAlias->target.index].source);
                }
                addAlias(results, alias->second, rhs);
            }
            if (context.relatedAlias) addAlias(results, *context.relatedAlias);
            auto details = format(results);
            if (entry.typeAlias && ((at.file == entry.name.file && at.begin == entry.name.begin)
                || declarations.importHovers.contains({at.file, at.begin}))) {
                if (auto target = bareAliasTarget(entry, at.file); !target.empty()) {
                    if (!details.empty()) target += "\n\n" + details;
                    details = std::move(target);
                }
            }
            if (entry.type && at.file == entry.name.file && at.begin == entry.name.begin) {
                const auto source = session.index->files.at(at.file)->ast.types[entry.type->index].source;
                const auto first = std::ranges::lower_bound(result.tokens, source.begin, {}, &Frontend::SourceRange::begin);
                for (auto token = first; token != result.tokens.end() && token->end <= source.end; ++token) {
                    if (declarations.text(*token) != "auto") continue;
                    for (const auto& group : results.groups)
                        if (group.first == "auto") result.hovers.insert_or_assign(token->begin,
                            Navigation::Hover{*token, format({{group}, results.dependencies}), {}});
                }
            }
            auto docs = documentation(entry.documentation.value_or(entry.name));
            if (docs.empty()) docs = entry.nativeDocumentation;
            if (!entry.exportDetails.empty()) {
                if (!docs.empty()) docs += "\n\n";
                docs += entry.exportDetails;
            }
            if (!session.types.layoutTypes.empty() && MemoryLayouts::typeName(entry.kind) &&
                (!entry.comptime || type > Frontend::TypeTable::inferred)) {
                const MemoryLayouts::IDs selected{type};
                const auto* ids = type > Frontend::TypeTable::inferred ? &selected : layouts.declared(entry, true);
                if (const auto summary = layouts.summary(ids); !summary.empty()) {
                    if (!docs.empty()) docs += "\n\n";
                    docs += summary;
                }
            }
            return {at, std::move(code), std::move(docs), std::move(prototype), std::move(details)};
        }
    };
} // namespace AOO::LSP