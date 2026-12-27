#pragma once

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "builtinNames.hpp"
#include "modules.hpp"

namespace AOO::Frontend {
    struct DeclarationBlocks {
        ModuleGraph& graph;
        const Interner& interner;
        const std::map<FileID, const ProgramFile*>& files;

        static inline std::vector<DeclarationRef> inSourceOrder(const std::vector<DeclarationRef>& blocks,
            const std::map<FileID, const ProgramFile*>& files) {
            auto ordered = blocks;
            std::ranges::sort(ordered, {}, [&](DeclarationRef ref) {
                const auto& file = *files.at(ref.file);
                const auto offset = file.ast.decls[ref.declaration.index].source.begin;
                return std::tuple{file.path.starts_with('<'), file.path, offset, ref.file};
            });
            return ordered;
        }

        inline void check() {
            for (const auto& [site, blocks] : graph.blocks) {
                const auto ordered = inSourceOrder(blocks, files);
                const auto& first = declaration(ordered.front());
                if (const auto* type = std::get_if<TypeDecl>(&first)) checkType(ordered, *type);
                else checkEnum(ordered, std::get<EnumDecl>(first));
            }
        }

    private:
        inline const DeclSyntax& declaration(DeclarationRef ref) const {
            return files.at(ref.file)->ast.decls[ref.declaration.index].syntax;
        }

        inline void error(SourceRange at, std::string_view code, std::string_view message) {
            graph.diagnostics.push_back({std::string(code), std::string(message), at});
        }

        inline void checkType(const std::vector<DeclarationRef>& blocks, const TypeDecl& first) {
            bool sawFields = false;
            for (const auto ref : blocks) {
                const auto& type = std::get<TypeDecl>(declaration(ref));
                if (type.body.positional != first.body.positional) {
                    error(type.name->at.source, "resolve.block-layout", "Every block of a type must use the same body brackets.");
                }
                for (auto member : type.body.members) {
                    const auto& decls = files.at(ref.file)->ast.decls;
                    if (const auto* wrapper = std::get_if<MemberDecl>(&decls[member.index].syntax)) member = wrapper->declaration;
                    if (std::holds_alternative<FieldDecl>(decls[member.index].syntax)) {
                        if (sawFields) error(decls[member.index].source, "resolve.block-fields", "All fields of a type must be in one declaration block.");
                        sawFields = true;
                        break;
                    }
                }
            }
        }

        using HeaderAtom = std::variant<std::string_view, ModuleBinding>;
        using HeaderType = std::vector<HeaderAtom>;

        inline std::optional<HeaderType> headerType(FileID file, TypeID id, std::vector<DeclarationRef>& aliases) const {
            const auto& syntax = files.at(file)->ast.types[id.index].syntax;
            if (const auto* builtin = std::get_if<BuiltinType>(&syntax)) return HeaderType{interner.text(builtin->spelling)};
            if (const auto* combination = std::get_if<TraitCombinationType>(&syntax)) {
                if (interner.text(combination->operation) != "&") return {};
                auto left = headerType(file, combination->left, aliases);
                const auto right = headerType(file, combination->right, aliases);
                if (!left || !right) return {};
                for (const auto& atom : *right) {
                    if (std::ranges::find(*left, atom) == left->end()) left->push_back(atom);
                }
                return left;
            }
            if (const auto* group = std::get_if<GroupType>(&syntax)) return headerType(file, group->type, aliases);
            std::optional<ModuleBinding> binding;
            if (const auto* named = std::get_if<NamedType>(&syntax)) {
                if (!named->name || named->arguments) return {};
                const Symbol key = named->name->symbol;
                if (detail::isPrimitiveTypeName(interner.text(key))) return HeaderType{interner.text(key)};
                const auto& scope = graph.files.at(file);
                if (interner.text(key) == "module") binding = scope.module;
                else if (const auto it = scope.imports.find(key); it != scope.imports.end()) binding = it->second;
                else if (const auto local = scope.names.find(key); local != scope.names.end()) binding = local->second;
            }
            else if (const auto* path = std::get_if<PathType>(&syntax)) {
                if (!path->segment.name || path->segment.arguments) return {};
                const auto* written = std::get_if<TypeID>(&path->base);
                if (!written) return {};
                const auto base = headerType(file, *written, aliases);
                if (!base || base->size() != 1 || !std::holds_alternative<ModuleBinding>(base->front())) return {};
                const auto* parent = std::get_if<ModuleID>(&std::get<ModuleBinding>(base->front()));
                if (!parent) return {};
                const auto& module = graph.modules[parent->index];
                const auto* root = std::get_if<NamedType>(&files.at(file)->ast.types[written->index].syntax);
                const bool current = root && root->name && interner.text(root->name->symbol) == "module";
                const auto step = module.lookupPathStep(path->segment.name->symbol, *parent == graph.files.at(file).module, current);
                if (const auto* found = std::get_if<ModuleBinding>(&step)) binding = *found;
            }
            if (!binding) return {};
            if (const auto* keyword = std::get_if<CKeywordType>(&*binding)) return HeaderType{keyword->primitive};
            if (const auto* ref = std::get_if<DeclarationRef>(&*binding)) {
                if (const auto* alias = std::get_if<AliasDecl>(&declaration(*ref))) {
                    if (alias->parameters || std::ranges::any_of(aliases, [&](DeclarationRef seen) { return seen == *ref; })) return {};
                    aliases.push_back(*ref);
                    const auto result = headerType(ref->file, alias->target, aliases);
                    aliases.pop_back();
                    return result;
                }
            }
            return HeaderType{*binding};
        }

        inline bool matchesHeader(FileID file, std::optional<TypeID> id, std::optional<HeaderType>& known) const {
            if (!id) return true;
            std::vector<DeclarationRef> aliases;
            auto value = headerType(file, *id, aliases);
            // The type checker handles headers whose identity depends on comptime arguments.
            if (!value) return true;
            if (known) return std::ranges::is_permutation(*known, *value);
            known = std::move(value);
            return true;
        }

        inline void checkEnum(const std::vector<DeclarationRef>& blocks, const EnumDecl& first) {
            bool sawVariants = false;
            bool unknown = false;
            std::optional<HeaderType> traits, tag;
            for (const auto ref : blocks) {
                const auto& enumeration = std::get<EnumDecl>(declaration(ref));
                const auto& body = enumeration.body;
                unknown |= body.hole.has_value() || !body.errors.empty() || files.at(ref.file)->hasError(body.at.source);
                const bool sameTraits = matchesHeader(ref.file, enumeration.trait, traits);
                const bool sameTag = matchesHeader(ref.file, enumeration.tagType, tag);
                if (
                    first.trait.has_value() != enumeration.trait.has_value()
                    || first.tagType.has_value() != enumeration.tagType.has_value()
                    || !sameTraits
                    || !sameTag
                ) {
                    error(enumeration.name->at.source, "resolve.enum-header", "Every block of an enum must specify the same traits and tag type.");
                }
                for (const auto& entry : body.variants) {
                    if (const auto* variant = std::get_if<Variant>(&entry); variant && variant->name) {
                        if (sawVariants) error(variant->at.source, "resolve.block-variants", "All variants of an enum must be in one declaration block.");
                        sawVariants = true;
                        break;
                    }
                }
            }
            if (!sawVariants && !unknown)
                error(first.name->at.source, "resolve.empty-enum", "An enum must declare at least one variant across its blocks.");
        }
    };
} // namespace AOO::Frontend