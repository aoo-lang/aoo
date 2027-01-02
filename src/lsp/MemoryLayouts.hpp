#pragma once

#include "Declarations.hpp"
#include "SourceLocations.hpp"
#include "types/TargetLayouts.hpp"

namespace AOO::LSP {
    struct MemoryLayouts {
        using ID = Frontend::SemanticTypeID;
        using Form = Frontend::TypeForm;
        using Range = Frontend::SourceRange;
        using IDs = std::set<ID>;

        const Boot::AnalysisSession& session;
        const Frontend::TypeTable& types = session.types.table;
        Frontend::TargetLayouts target{types, [this](ID id) { return layoutMembers(id); }};

        inline explicit MemoryLayouts(const Boot::AnalysisSession& session) : session(session) {}

        static inline bool typeName(SymbolKind kind) {
            return kind == SymbolKind::Type || kind == SymbolKind::Struct || kind == SymbolKind::Enum;
        }

        inline const IDs* at(Range source) const {
            const auto found = session.types.layoutTypes.find(source);
            return found == session.types.layoutTypes.end() ? nullptr : &found->second;
        }

        inline const IDs* declared(const Declarations::Entry& entry, bool concreteOnly = false) const {
            if (!(entry.typeAlias && concreteOnly))
                if (const auto* found = at(entry.name)) return found;
            if (entry.typeAlias && !entry.typeAlias->trait && !entry.comptime)
                return at(tree(entry.name.file).types[entry.typeAlias->target.index].source);
            return nullptr;
        }

        inline std::string summary(const IDs* ids) {
            if (!ids || ids->size() != 1) return {};
            try {
                const auto& layout = target.get(*ids->begin());
                return std::format("Size: {} byte{}. Alignment: {} byte{}.", layout.size, layout.size == 1 ? "" : "s",
                    layout.alignment, layout.alignment == 1 ? "" : "s");
            } catch (const std::runtime_error&) {
                return {};
            }
        }

        inline std::optional<ID> primitive(std::string_view name) const {
            return types.find({Form::Primitive, std::string(name)});
        }

        struct Selection {
            std::string subject, name;
            IDs types{};
            bool generic = false;
        };

        inline Selection select(const Declarations& declarations, Frontend::FileID file, std::size_t offset) const {
            if (const auto* names = session.resolved.contains(file) ? &session.resolved.at(file) : nullptr) {
                for (const auto& use : names->uses) {
                    if (use.range.begin > offset || offset > use.range.end) continue;
                    if (use.name && session.names.text(*use.name) == "#target") return {};
                    if (use.target.identity)
                        if (const auto* ref = std::get_if<Frontend::DeclarationRef>(&*use.target.identity);
                            ref && declarations.compilerProvided(ref->file)) return {};
                    if (use.target.status == Frontend::NameStatus::Builtin && use.target.kind == "type") {
                        const auto spelling = declarations.text(use.range);
                        if (const auto id = primitive(spelling)) return {"syntax", spelling, {*id}};
                    }
                    const auto* entry = declarations.find(use.target);
                    if (!entry || !typeName(entry->kind)) continue;
                    if (const auto* node = std::get_if<Frontend::TypeID>(&use.node))
                        if (const auto* ids = at(tree(file).types[node->index].source))
                            return named(declarations, *entry, ids);
                    return named(declarations, *entry, declared(*entry));
                }
            }
            const auto& sites = declarations.sites;
            const auto after = sites.upper_bound({file, offset});
            if (after != sites.begin()) {
                const auto& entry = std::prev(after)->second;
                if (entry.name.file == file && offset <= entry.name.end && typeName(entry.kind))
                    return named(declarations, entry, declared(entry));
            }
            if (const auto found = session.types.files.find(file); found != session.types.files.end())
                for (const auto literal : found->second.typeLiterals) {
                    const auto source = tree(file).exprs[literal].source;
                    if (source.begin <= offset && offset <= source.end) {
                        const auto spelling = declarations.text(source);
                        if (const auto id = primitive(spelling)) return {"syntax", spelling, {*id}};
                    }
                }
            const Range* best = nullptr;
            const IDs* chosen = nullptr;
            for (auto it = session.types.layoutTypes.lower_bound({file, 0, 0});
                it != session.types.layoutTypes.end() && it->first.file == file && it->first.begin <= offset; ++it) {
                const auto& source = it->first;
                if (offset <= source.end && (!best || source.end - source.begin < best->end - best->begin)) {
                    best = &source;
                    chosen = &it->second;
                }
            }
            if (best) return {"syntax", declarations.text(*best), *chosen};
            return {};
        }

        inline json::Object query(const Selection& selection, const json::Object& params, std::string_view triple) {
            const auto current = params.getString("subject");
            if (selection.subject.empty() || (current && *current != selection.subject))
                return json::Object{{"status", "missing"}, {"message", "The type could not be found."}};
            json::Object result{{"subject", selection.subject}, {"name", selection.name}, {"target", std::string(triple)}};
            if (selection.types.empty()) {
                result["status"] = "unavailable";
                result["message"] = selection.generic ? "This program has no concrete instances of the type."
                    : "The type is incomplete or has no concrete layout.";
                return result;
            }
            const auto instances = instanceNames(selection.types);
            json::Array choices;
            for (const auto& [name, id] : instances) choices.push_back(name);
            result["instances"] = std::move(choices);
            const auto selected = params.getString("instance");
            const auto found = selected ? instances.find(selected->str()) : instances.end();
            if (found == instances.end() && instances.size() != 1) {
                result["status"] = "choose";
                return result;
            }
            const auto& [name, id] = *(found == instances.end() ? instances.begin() : found);
            result["instance"] = name;
            try {
                const auto& layout = target.get(id);
                std::set<std::string, std::less<>> expanded;
                if (const auto* keys = params.getArray("expanded"))
                    for (const auto& key : *keys) if (const auto text = key.getAsString()) expanded.insert(text->str());
                json::Array rows;
                describe(rows, id, 0, {}, 0, expanded);
                const auto bytes = padding(id);
                result["status"] = "ready";
                result["size"] = std::to_string(layout.size);
                result["alignment"] = layout.alignment;
                result["padding"] = std::to_string(bytes);
                result["rows"] = std::move(rows);
            } catch (const std::runtime_error& issue) {
                result["status"] = "unavailable";
                result["message"] = std::string(issue.what());
            }
            return result;
        }

    private:
        struct Row {
            std::string name, type;
            std::uint64_t offset, size;
            ID child{};
            std::string note{};
            bool variant = false;
        };
        std::map<ID, std::uint64_t> paddingBytes{};

        inline std::string argumentFiles(ID id) const {
            const auto owner = types[id].declaration;
            std::set<ID> visited;
            std::set<std::string> paths;
            const auto visit = [&](this const auto& visit, ID part) -> void {
                if (!visited.insert(part).second) return;
                const auto& shape = types[part];
                if (shape.declaration && (!owner || shape.declaration->first != owner->first)) {
                    const auto path = session.sources.file(shape.declaration->first).path();
                    paths.emplace(path.substr(path.find_last_of("/\\") + 1));
                }
                for (const auto child : shape.parts) visit(child);
                for (const auto child : shape.captures) visit(child);
            };
            visit(id);
            std::string files;
            for (const auto& path : paths) {
                if (!files.empty()) files += ", ";
                files += path;
            }
            return files;
        }

        inline std::map<std::string, ID> instanceNames(const IDs& ids) const {
            std::map<std::string, std::vector<ID>> byName;
            for (const auto id : ids) byName[types.spelling(id)].push_back(id);
            std::map<std::string, ID> instances;
            for (const auto& [name, group] : byName)
                for (const auto id : group) {
                    const auto files = group.size() == 1 ? std::string{} : argumentFiles(id);
                    const auto label = files.empty() ? name : name + " [" + files + "]";
                    auto choice = label;
                    for (std::size_t i = 2; instances.contains(choice); ++i) choice = std::format("{} ({})", label, i);
                    instances.emplace(std::move(choice), id);
                }
            return instances;
        }

        inline const Frontend::AST& tree(Frontend::FileID file) const { return session.index->files.at(file)->ast; }

        inline Selection named(const Declarations& declarations, const Declarations::Entry& entry, const IDs* ids) const {
            const auto name = declarations.text(entry.name);
            const auto file = session.sources.file(entry.name.file).path();
            return {"declaration:" + std::string(file) + "\n" + name, name, ids ? *ids : IDs{}, entry.comptime != nullptr};
        }

        inline const Frontend::NameIndex::TypeMembers* members(ID id) const {
            const auto& shape = types[id];
            if (!shape.declaration) return nullptr;
            const auto found = session.index->members.find(*shape.declaration);
            return found == session.index->members.end() ? nullptr : &found->second;
        }

        inline ID fieldType(ID owner, Frontend::DeclarationRef field) const {
            const auto found = session.types.fieldTypes.find({owner, field.file, field.declaration.index, field.declarator, field.fieldElement});
            if (found == session.types.fieldTypes.end() || found->second <= Frontend::TypeTable::inferred)
                throw std::runtime_error("A field type could not be resolved.");
            return found->second;
        }

        inline std::optional<Frontend::LayoutMembers> layoutMembers(ID id) const {
            const auto* record = members(id);
            if (!record || !record->completeBody) throw std::runtime_error("The type declaration is incomplete or contains a hole.");
            if (record->enumeration) {
                const auto found = session.types.enums.find(id);
                if (found == session.types.enums.end()) return {};
                return Frontend::layoutMembers(found->second);
            }
            Frontend::LayoutMembers shape;
            for (auto field : session.types.fieldsOf(id, record->fields)) shape.elements.push_back(fieldType(id, field));
            return shape;
        }

        inline ID representation(ID id) const {
            id = types.valueType(id);
            while (types[id].form == Form::Nullable) id = types.valueType(types[id].parts.front());
            return id;
        }

        inline bool expandable(ID id) const {
            if (id <= Frontend::TypeTable::inferred) return false;
            const auto base = representation(id);
            const auto form = types[base].form;
            return form == Form::Nominal || form == Form::Array || form == Form::Closure || form == Form::Function
                || form == Form::Slice || form == Form::Range || form == Form::InclusiveRange || form == Form::Iterator
                || (form == Form::Pointer && types.pointedTrait(base) != Frontend::TypeTable::deferred);
        }

        inline Row field(std::string name, ID type, std::uint64_t offset) {
            return {std::move(name), types.spelling(type), offset, target.get(type).size, type};
        }

        inline std::vector<Row> parts(ID id) {
            const auto& layout = target.get(id);
            id = representation(id);
            const auto& shape = types[id];
            const auto word = [&](std::size_t i, std::string name, std::string type) -> Row {
                const auto end = i + 1 < layout.offsets.size() ? layout.offsets[i + 1] : layout.size;
                return {std::move(name), std::move(type), layout.offsets[i], end - layout.offsets[i]};
            };
            switch (shape.form) {
                case Form::Nominal: {
                    const auto* record = members(id);
                    std::vector<Row> rows;
                    if (record->enumeration) {
                        const auto& enumeration = session.types.enums.at(id);
                        const bool tagged = types[enumeration.tag].name != "void";
                        if (tagged) rows.push_back(field("Tag", enumeration.tag, layout.offsets[0]));
                        const auto storage = layout.offsets[1];
                        rows.push_back({"Payload storage", {}, storage, layout.payloadSize, {},
                            "Variants share these bytes."});
                        for (const auto ref : record->variants) {
                            const auto& syntax = std::get<Frontend::EnumDecl>(tree(ref.file).decls[ref.declaration.index].syntax);
                            const auto& variant = std::get<Frontend::Variant>(syntax.body.variants[ref.declarator]);
                            const auto name = variant.name ? std::string(session.names.text(variant.name->symbol)) : std::string{};
                            const auto payload = variant.payload ? enumeration.payloadTypes.find({ref.file, variant.payload->index})
                                : enumeration.payloadTypes.end();
                            auto row = payload != enumeration.payloadTypes.end() ? field(name, payload->second, storage)
                                : Row{name, "void", storage, 0};
                            row.variant = true;
                            if (tagged) {
                                const auto tag = std::ranges::find_if(enumeration.discriminants, [&](const auto& value) { return value.first == ref; });
                                if (tag == enumeration.discriminants.end()) throw std::runtime_error("A variant tag could not be resolved.");
                                row.note = "Tag " + std::to_string(tag->second);
                            }
                            rows.push_back(std::move(row));
                        }
                        return rows;
                    }
                    const auto& fields = session.types.fieldsOf(id, record->fields);
                    for (std::size_t i = 0; i < fields.size(); ++i) {
                        const auto ref = fields[i];
                        const auto& decl = std::get<Frontend::FieldDecl>(tree(ref.file).decls[ref.declaration.index].syntax);
                        const auto& binding = decl.fields[ref.declarator];
                        auto name = binding.name && !ref.fieldElement ? std::string(session.names.text(binding.name->symbol))
                            : "[" + std::to_string(i) + "]";
                        rows.push_back(field(std::move(name), fieldType(id, ref), layout.offsets[i]));
                    }
                    return rows;
                }
                case Form::Slice:
                    return {word(0, "Data", types.spelling(shape.parts.front()) + "*"), word(1, "Length", "usize")};
                case Form::Function:
                    return {word(0, "Code pointer", "void*"), word(1, "Data block pointer", "void*")};
                case Form::Pointer:
                    if (types.pointedTrait(id) != Frontend::TypeTable::deferred)
                        return {word(0, "Data pointer", "void*"), word(1, "Dispatch table pointer", "void*")};
                    break;
                case Form::Iterator:
                    return {{"Frame pointer", "void*", 0, layout.size, {}, "The frame is on the heap and is not shown."}};
                case Form::Closure: {
                    const auto pointerSize = target.functionBlockPrefix().offsets[1];
                    std::vector<Row> rows{{"Code pointer", "void*", layout.offsets[0], pointerSize}};
                    for (std::size_t i = 0; i < shape.captures.size(); ++i)
                        rows.push_back(field("Capture " + std::to_string(i + 1), shape.captures[i], layout.offsets[i + 1]));
                    return rows;
                }
                case Form::Range:
                case Form::InclusiveRange:
                    return {field("Start", shape.parts.front(), layout.offsets[0]), field("End", shape.parts.front(), layout.offsets[1])};
                default: break;
            }
            return {{types.spelling(id), types.spelling(id), 0, layout.size}};
        }

        inline std::uint64_t padding(ID id) {
            if (const auto found = paddingBytes.find(id); found != paddingBytes.end()) return found->second;
            const auto base = representation(id);
            const auto& shape = types[base];
            std::uint64_t total = target.get(id).size;
            if (shape.form == Form::Array) total = *shape.length ? padding(shape.parts.front()) * *shape.length : 0;
            else for (const auto& row : parts(id)) if (!row.variant) {
                total -= row.size;
                if (row.child > Frontend::TypeTable::inferred) total += padding(row.child);
            }
            paddingBytes.emplace(id, total);
            return total;
        }

        inline void describe(json::Array& rows, ID id, std::uint64_t base, const std::string& path, unsigned depth,
            const std::set<std::string, std::less<>>& expanded) {
            const auto emit = [&](const Row& part, const std::string& key, bool padding) {
                const bool canExpand = !padding && expandable(part.child);
                json::Object row{{"key", key}, {"name", part.name}, {"type", part.type},
                    {"offset", std::to_string(base + part.offset)}, {"size", std::to_string(part.size)}, {"depth", depth},
                    {"kind", padding ? "padding" : part.variant ? "variant" : "part"}, {"note", part.note},
                    {"expandable", canExpand}, {"expanded", canExpand && expanded.contains(key)}};
                rows.push_back(std::move(row));
                if (canExpand && expanded.contains(key))
                    describe(rows, part.child, base + part.offset, key + "/", depth + 1, expanded);
            };
            const auto& layout = target.get(id);
            const auto& shape = types[representation(id)];
            if (shape.form == Form::Array) {
                auto element = field("Element", shape.parts.front(), 0);
                element.note = std::to_string(*shape.length) + " elements, stride " + std::to_string(element.size) + " bytes";
                // An empty array has no element in its storage, but still describes the element type.
                emit(element, path + "element", false);
                return;
            }
            const auto fields = parts(id);
            std::uint64_t end = 0;
            for (std::size_t i = 0; i < fields.size(); ++i) {
                const auto& part = fields[i];
                if (part.offset > end && !part.variant)
                    emit({"Padding", {}, end, part.offset - end}, path + "padding" + std::to_string(i), true);
                emit(part, path + std::to_string(i), false);
                if (!part.variant) end = part.offset + part.size;
            }
            if (end < layout.size) emit({"Padding", {}, end, layout.size - end}, path + "padding", true);
        }
    };
} // namespace AOO::LSP