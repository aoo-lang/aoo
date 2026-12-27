#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "DeclarationBlocks.hpp"
#include "names.hpp"

namespace AOO::Frontend {
    struct NameIndex {
        SymbolTable<bool> fieldPackNames;
        const ModuleGraph& graph;
        const CImports& cImports;
        std::map<FileID, const ProgramFile*> files;
        struct TypeMembers {
            SymbolTable<NameTarget> names;
            std::vector<std::pair<SourceRange, SourceRange>> duplicateNames;
            SymbolTable<Symbol> fieldVisibility;
            std::vector<SourceRange> typeBodies;
            std::vector<DeclarationRef> fields;
            std::vector<DeclarationRef> methods;
            std::vector<DeclarationRef> variants;
            SymbolTable<std::size_t> fieldPacks;
            std::vector<DeclarationRef> operators;
            std::vector<DeclarationRef> implementations;
            std::vector<DeclarationRef> destructors;
            std::vector<DeclarationRef> duplications;
            std::vector<DeclarationRef> blocks;
            bool enumeration = false;
            bool positional = false;
            bool complete = true;
            bool completeBody = true;

            inline bool fieldVisible(Symbol field, SourceRange use, const Interner& interner) const {
                const auto visibility = fieldVisibility.find(field);
                if (visibility == fieldVisibility.end() ? enumeration : interner.text(visibility->second) == "public") return true;
                return std::ranges::any_of(
                    typeBodies,
                    [&](SourceRange body) {
                        return body.file == use.file && body.begin <= use.begin && use.end <= body.end;
                    }
                );
            }
        };
        std::map<std::pair<FileID, std::size_t>, TypeMembers> members;

        inline NameIndex(const ModuleGraph& modules, std::span<const ProgramFile> inputs, const CImports& headers = CImports::empty()) : graph(modules), cImports(headers) {
            for (const auto& input : inputs) files.emplace(input.ast.file, &input);
            for (const auto& [site, blocks] : graph.blocks) {
                auto& table = members[site];
                table.blocks = blocks;
                for (const auto ref : DeclarationBlocks::inSourceOrder(blocks, files)) {
                    const auto& ast = files.at(ref.file)->ast;
                    const auto& syntax = ast.decls[ref.declaration.index].syntax;
                    const auto& file = *files.at(ref.file);
                    table.completeBody &= !file.hasError(ast.decls[ref.declaration.index].source);
                    if (const auto* type = std::get_if<TypeDecl>(&syntax)) {
                        table.completeBody &= !type->body.hole && type->body.errors.empty();
                        table.complete &= !type->parameters;
                        table.typeBodies.push_back(type->body.at.source);
                        table.positional |= type->body.positional;
                        addMembers(table, ast, type->body.members, type->parameters ? &*type->parameters : nullptr);
                        for (const auto& [name, slot] : table.fieldPacks) fieldPackNames.emplace(name, true);
                    }
                    if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                        table.completeBody &= !enumeration->body.hole && enumeration->body.errors.empty();
                        table.complete &= !enumeration->parameters;
                        table.enumeration = true;
                        table.typeBodies.push_back(enumeration->body.at.source);
                        for (std::size_t i = 0; i < enumeration->body.variants.size(); ++i) {
                            const auto* item = std::get_if<Variant>(&enumeration->body.variants[i]);
                            const DeclarationRef variant{ast.file, ref.declaration, i};
                            if (item && add(table, item->name, variant, "variant")) table.variants.push_back(variant);
                        }
                        addMembers(table, ast, enumeration->body.members);
                    }
                }
                table.complete &= table.completeBody;
            }
        }

        inline NameTarget describe(ModuleBinding binding, SourceRange at, NameStatus status) const {
            std::string_view kind = "module";
            if (const auto* ref = std::get_if<DeclarationRef>(&binding)) {
                const auto& node = files.at(ref->file)->ast.decls[ref->declaration.index];
                kind = std::visit([](const auto& decl) { return decl.kind; }, node.syntax);
            }
            else if (std::holds_alternative<CDeclaration>(binding)) kind = "C";
            else if (std::holds_alternative<CKeywordType>(binding)) kind = "CKeywordType";
            return {status, kind, binding, at};
        }

    private:
        static inline bool add(
            TypeMembers& table,
            const std::optional<SpelledName>& name,
            DeclarationRef ref,
            std::string_view kind
        ) {
            if (!name) return true;
            const auto [first, fresh] = table.names.emplace(name->symbol, NameTarget{NameStatus::Declaration, kind, ref, name->at.source});
            if (!fresh) table.duplicateNames.emplace_back(name->at.source, *first->second.binding);
            return fresh;
        }

    public:
        static inline void addMembers(TypeMembers& table, const AST& ast, const std::vector<DeclID>& ids, const ComptimeParameterList* params = nullptr) {
            std::optional<Symbol> section;
            for (auto id : ids) {
                auto visibility = section;
                if (const auto* wrapper = std::get_if<MemberDecl>(&ast.decls[id.index].syntax)) {
                    if (wrapper->visibility) visibility = wrapper->visibility;
                    id = wrapper->declaration;
                }
                const auto& syntax = ast.decls[id.index].syntax;
                if (const auto* specifier = std::get_if<VisibilityDecl>(&syntax)) section = specifier->visibility;
                else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) {
                    for (std::size_t i = 0; i < fields->fields.size(); ++i) {
                        const auto& name = fields->fields[i].name;
                        if (!add(table, name, {ast.file, id, i}, fields->pack ? "field-pack" : "field")) continue;
                        table.fields.push_back({ast.file, id, i});
                        if (fields->pack && name && params) {
                            const auto* element = std::get_if<NamedType>(&ast.types[fields->type.index].syntax);
                            if (element && element->name && !element->arguments && !element->cRoot)
                                for (std::size_t slot = 0; slot < params->items.size(); ++slot) {
                                    const auto& param = params->items[slot];
                                    if (param.pack && param.name && param.name->symbol == element->name->symbol)
                                        table.fieldPacks.emplace(name->symbol, slot);
                                }
                        }
                        if (name && visibility) table.fieldVisibility.emplace(name->symbol, *visibility);
                    }
                }
                else if (const auto* field = std::get_if<FieldRequirementDecl>(&syntax)) {
                    if (!add(table, field->name, {ast.file, id}, "requirement")) continue;
                    table.fields.push_back({ast.file, id});
                    if (field->name && visibility) table.fieldVisibility.emplace(field->name->symbol, *visibility);
                }
                else if (const auto* method = std::get_if<FunctionDecl>(&syntax)) {
                    table.methods.push_back({ast.file, id});
                    if (add(table, method->name, {ast.file, id}, "method") && method->name && visibility) table.fieldVisibility.emplace(method->name->symbol, *visibility);
                }
                else if (std::holds_alternative<DestructorDecl>(syntax)) table.destructors.push_back({ast.file, id});
                else if (std::holds_alternative<DupDecl>(syntax)) table.duplications.push_back({ast.file, id});
                else if (std::holds_alternative<OperatorDecl>(syntax)) table.operators.push_back({ast.file, id});
                else if (std::holds_alternative<TraitImplementationDecl>(syntax)) table.implementations.push_back({ast.file, id});
            }
        }
    };
} // namespace AOO::Frontend