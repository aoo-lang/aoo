#pragma once

#include "ASTBodyLowerer.hpp"

namespace AOO::Frontend::detail {
    struct ASTLowerer : ASTBodyLowerer<ASTLowerer> {
        friend struct ASTBodyLowerer<ASTLowerer>;
        using ASTBodyLowerer::ASTBodyLowerer;

        // A top-level condition is checked in an isolated file. No name in a
        // branch can influence the declarations that the module exports.
        inline AST isolatedCondition(NodeID head) {
            Parts parts(*this, head);
            const auto expr = needExpr(parts);
            const auto site = origin(head);
            const auto type = append<TypeID>(ast.types, head, NamedType{SpelledName{site, symbol("bool")}, false, {}});
            Declarator test{site, SpelledName{site, symbol("#condition")}, {}, symbol("="), expr, {}};
            ast.declarations.push_back(append<DeclID>(ast.decls, head, VariableDecl{type, {std::move(test)}}));
            return std::move(ast);
        }

        inline AST lower() {
            lowerItems(parsed.root, {});
            return std::move(ast);
        }

        inline void lowerItems(NodeID parent, std::optional<Symbol> section) {
            for (const auto id : parsed.nodes[parent].children) {
                if (category(id) == K::TopLevelIf) {
                    lowerItems(id, section);
                    continue;
                }
                if (category(id) == K::IfHead || category(id) == K::DiscardedBlock) continue;
                if (category(id) == K::TopLevelBlock) {
                    lowerItems(id, section);
                    continue;
                }
                if (category(id) == K::CompilerStatement) {
                    Parts parts(*this, id);
                    ast.compilerStatements.push_back(needExpr(parts));
                    continue;
                }
                if (category(id) == K::Token || category(id) == K::IgnoredCompilerModifier) continue;
                if (category(id) == K::ModuleDecl && !ast.module && ast.declarations.empty()) {
                    Parts parts(*this, id);
                    ast.module = ModulePath{origin(id), parts.names(), recovery(parts, ASTCategory::Decl)};
                }
                else {
                    auto item = declaration(id);
                    const auto& syntax = ast.decls[item.index].syntax;
                    if (const auto* marker = std::get_if<VisibilityDecl>(&syntax)) section = marker->visibility;
                    else if (section && among(category(id), {K::TypeAlias, K::TraitAlias, K::TypeDecl, K::EnumDecl, K::TraitDecl, K::FunctionDecl, K::VariableDecl})) {
                        item = append<DeclID>(ast.decls, id, DeclSyntax{TopLevelVisibilityDecl{{}, *section, item}}, {});
                    }
                    ast.declarations.push_back(item);
                }
            }
        }

    private:
        inline std::optional<DeclarationCondition> declarationCondition(Parts& owner) {
            const auto id = owner.take(K::DeclCondition);
            if (!id) return {};
            Parts parts(*this, *id);
            const auto condition = needExpr(parts);
            return DeclarationCondition{origin(*id), condition, recovery(parts, ASTCategory::Expr)};
        }

        inline std::optional<VoidContracts> voidContracts(Parts& owner) {
            const auto id = owner.take(K::VoidContracts);
            if (!id) return {};
            Parts parts(*this, *id);
            std::vector<PartialVoid> items;
            while (const auto entry = parts.take(K::PartialVoid)) {
                Parts contract(*this, *entry);
                std::vector<SpelledName> path;
                if (const auto self = contract.token({"self"})) path.push_back(spelledName(*self));
                while (auto name = contract.name()) path.push_back(*name);
                items.push_back({origin(*entry), std::move(path), recovery(contract, ASTCategory::Decl)});
            }
            return VoidContracts{origin(*id), std::move(items), recovery(parts, ASTCategory::Decl)};
        }

        inline DeclarationBody declarationBody(Parts& owner) {
            const auto id = owner.take(K::MemberBody);
            if (!id) return {origin(owner.owner), false, {}, {}, {}};
            Parts parts(*this, *id);
            const bool positional = parts.has("[");
            const auto marker = hole(parts);
            std::vector<DeclID> members;
            while (const auto member = parts.declaration()) members.push_back(declaration(*member));
            return {origin(*id), positional, marker, std::move(members), recovery(parts, ASTCategory::Decl)};
        }

        inline Variant enumVariant(NodeID id) {
            Parts parts(*this, id);
            const auto name = parts.name();
            const auto payload = parts.has("(") ? std::optional{needType(parts)} : std::nullopt;
            const auto tag = parts.has("=") ? std::optional{needExpr(parts)} : std::nullopt;
            return {origin(id), name, payload, tag, recovery(parts, ASTCategory::Decl)};
        }

        inline EnumBody enumBody(Parts& owner) {
            const auto id = owner.take(K::EnumBody);
            if (!id) return {origin(owner.owner), {}, {}, {}, {}};
            Parts parts(*this, *id);
            const auto marker = hole(parts);
            std::vector<std::variant<Variant, FailureSection>> variants;
            while (const auto entry = parts.find([&](NodeID child) {
                return among(category(child), {K::VariantDecl, K::FailureSection});
            })) {
                if (category(*entry) == K::VariantDecl) variants.emplace_back(enumVariant(*entry));
                else variants.emplace_back(FailureSection{origin(*entry)});
            }
            std::vector<DeclID> members;
            while (const auto member = parts.declaration()) members.push_back(declaration(*member));
            return {origin(*id), marker, std::move(variants), std::move(members), recovery(parts, ASTCategory::Decl)};
        }

        inline ImportBranch importBranch(NodeID id) {
            Parts parts(*this, id);
            const auto at = origin(id);
            switch (category(id)) {
                case K::ImportBranch: {
                    const auto name = importPathAndAlias(parts);
                    auto children = importChildren(parts);
                    return {ImportName{at, name.path, name.alias, std::move(children), recovery(parts, ASTCategory::Decl)}};
                }
                case K::ImportList: {
                    auto branches = importChildren(parts);
                    return {ImportGroup{at, std::move(branches), recovery(parts, ASTCategory::Decl)}};
                }
                case K::ImportWildcard: {
                    return {ImportWildcard{at, recovery(parts, ASTCategory::Decl)}};
                }
                default:
                    return {std::get<DeclID>(errorNode(id, ASTCategory::Decl))};
            }
        }

        inline std::vector<ImportBranch> importChildren(Parts& parts) {
            std::vector<ImportBranch> result;
            while (const auto child = parts.find([&](NodeID id) {
                return among(category(id), {K::ImportBranch, K::ImportList, K::ImportWildcard});
            })) {
                result.push_back(importBranch(*child));
            }
            return result;
        }

        inline ImportPathAndAlias importPathAndAlias(Parts& parts) {
            auto names = parts.names();
            std::optional<SpelledName> alias;
            if (const auto as = parts.token({"as"})) {
                if (const auto excluded = parts.token({"void"})) alias = spelledName(*excluded);
                else if (!names.empty() && names.back().at.source.begin > origin(*as).source.begin) {
                    alias = names.back();
                    names.pop_back();
                }
            }
            return {std::move(names), alias};
        }

        inline ImportDecl importDecl(Parts& parts) {
            const bool module = parts.has("module");
            const bool fromC = parts.has("\"C\"");
            const bool reexport = category(parts.owner) == K::ReExport;
            auto names = importPathAndAlias(parts);
            std::optional<ImportBranch> tail;
            if (const auto branch = parts.find([&](NodeID id) {
                return among(category(id), {K::ImportBranch, K::ImportList, K::ImportWildcard});
            })) {
                tail = importBranch(*branch);
            }
            return {module && !reexport, reexport, fromC, module && reexport, std::move(names.path), names.alias, std::move(tail)};
        }

        inline Declarator declarator(NodeID id) {
            Parts parts(*this, id);
            const auto name = parts.name();
            auto parameters = optionalComptimeParameters(parts);
            auto op = parts.keyword({"=", ":="});
            bool directList = false;
            if (!op) {
                // A direct braced declarator has no other initializer operator token.
                for (const auto child : parts.children) {
                    if (category(child) == K::FieldInitializerList) {
                        op = symbol("{");
                        break;
                    }
                    if (category(child) == K::PositionalInitializerList) {
                        directList = true;
                        op = symbol("=");
                        break;
                    }
                }
            }
            const auto initializer = needExpr(parts);
            if (directList)
                if (auto* list = std::get_if<InitializerExpr>(&ast.exprs[initializer.index].syntax)) list->directDeclarator = name;
            return {origin(id), name, std::move(parameters), op, initializer, recovery(parts, ASTCategory::Decl)};
        }

        inline std::vector<FieldBinding> fieldBindings(Parts& parts) {
            std::vector<FieldBinding> fields;
            for (std::size_t i = 0; i < parts.children.size(); ++i) {
                if (parts.used[i]) continue;
                const auto id = parts.children[i];
                if (tokenKind(id) == TokenKind::Identifier) {
                    fields.push_back({{origin(id).source, parts.owner}, spelledName(id), {}});
                    parts.used[i] = true;
                }
                else if (!fields.empty() && (isExpr(category(id)) || isType(category(id)))) {
                    auto& current = fields.back();
                    current.initializer = expression(id);
                    current.at.source = unite(current.at.source, origin(id).source);
                    parts.used[i] = true;
                }
            }
            return fields;
        }

        inline std::vector<PathSegment> traitReference(Parts& parts) {
            std::vector<PathSegment> segments;
            for (std::size_t i = 0; i < parts.children.size(); ++i) {
                if (parts.used[i]) continue;
                const auto id = parts.children[i];
                if (category(id) == K::Token && text(id) == "in") break;
                if (tokenKind(id) != TokenKind::Identifier && !(segments.empty() && category(id) == K::Token && text(id) == "module")) continue;
                PathSegment segment{spelledName(id), {}, {}};
                parts.used[i] = true;
                if (i + 1 < parts.children.size() && category(parts.children[i + 1]) == K::ComptimeArguments) {
                    ++i;
                    segment.arguments = comptimeArguments(parts.children[i]);
                    parts.used[i] = true;
                }
                segments.push_back(std::move(segment));
            }
            return segments;
        }

        inline std::optional<TypeID> optionalTraitType(Parts& parts) {
            if (const auto id = parts.find([&](NodeID child) {
                return isType(category(child)) || category(child) == K::FoldExpansion;
            })) {
                return type(*id);
            }
            return {};
        }

        inline std::optional<TypeID> operatorType(Parts& parts, bool conversion) {
            bool afterOp = false;
            if (const auto id = parts.find([&](NodeID child) {
                if (category(child) == K::Token && text(child) == "op") afterOp = true;
                return afterOp == conversion && isType(category(child));
            })) {
                return type(*id);
            }
            return {};
        }

        inline DeclID declaration(NodeID id) {
            Parts parts(*this, id);
            const auto appendDecl = [&](DeclSyntax syntax) {
                return append<DeclID>(ast.decls, id, std::move(syntax), recovery(parts, ASTCategory::Decl));
            };
            switch (category(id)) {
                case K::TopLevelVisibility: {
                    const auto visibility = parts.keyword({"public", "private"});
                    return appendDecl(TopLevelVisibilityDecl{visibility, *visibility, needDecl(parts)});
                }
                case K::Export:
                    return appendDecl(ExportDecl{parts.has("\"C\""), needDecl(parts)});
                case K::ImportDecl:
                case K::ReExport:
                    return appendDecl(importDecl(parts));
                case K::FunctionDecl: {
                    FunctionDecl function{
                        needType(parts),
                        parts.name(),
                        optionalComptimeParameters(parts),
                        requiredParameters(parts),
                        voidContracts(parts),
                        declarationCondition(parts),
                        {}
                    };
                    function.bodyExpressions.first = ast.exprs.size();
                    function.body = optionalStmt(parts);
                    function.bodyExpressions.second = ast.exprs.size();
                    return appendDecl(std::move(function));
                }
                case K::OperatorDecl: {
                    const auto result = operatorType(parts, false);
                    const auto conversion = operatorType(parts, true);
                    return appendDecl(OperatorDecl{
                        result,
                        operatorName(parts, conversion),
                        optionalComptimeParameters(parts),
                        requiredParameters(parts),
                        declarationCondition(parts),
                        optionalStmt(parts)
                    });
                }
                case K::VariableDecl: {
                    const auto variableType = needType(parts);
                    std::vector<Declarator> bindings;
                    for (const auto child : parts.takeAll(K::Declarator)) bindings.push_back(declarator(child));
                    return appendDecl(VariableDecl{variableType, std::move(bindings)});
                }
                case K::FieldDecl:
                    return appendDecl(FieldDecl{needType(parts), fieldBindings(parts), parts.has("...")});
                case K::FieldRequirement:
                    return appendDecl(FieldRequirementDecl{needType(parts), parts.name()});
                case K::TypeDecl:
                    return appendDecl(TypeDecl{
                        parts.name(),
                        optionalComptimeParameters(parts),
                        declarationCondition(parts),
                        declarationBody(parts)
                    });
                case K::EnumDecl: {
                    const auto name = parts.name();
                    auto parameters = optionalComptimeParameters(parts);
                    auto condition = declarationCondition(parts);
                    // Consume the types in source order even during recovery.
                    std::optional<TypeID> tagType, trait;
                    for (auto child : parts.children) {
                        if (category(child) != K::Token) continue;
                        if (text(child) == "as") tagType = optionalType(parts);
                        if (text(child) == "for") trait = optionalTraitType(parts);
                    }
                    return appendDecl(EnumDecl{name, std::move(parameters), std::move(condition), trait, tagType, enumBody(parts)});
                }
                case K::TraitDecl:
                    return appendDecl(TraitDecl{parts.name(), optionalComptimeParameters(parts), declarationBody(parts)});
                case K::TypeAlias:
                case K::TraitAlias: {
                    const bool trait = category(id) == K::TraitAlias;
                    const auto name = parts.name();
                    auto parameters = optionalComptimeParameters(parts);
                    const auto target = trait ? optionalTraitType(parts) : optionalType(parts);
                    return appendDecl(AliasDecl{trait, name, std::move(parameters), target ? *target : needType(parts)});
                }
                case K::TraitImpl:
                case K::InlineTraitImpl: {
                    const bool nested = category(id) == K::InlineTraitImpl;
                    auto trait = traitReference(parts);
                    const auto target = nested ? std::nullopt : std::optional{needType(parts)};
                    return appendDecl(TraitImplementationDecl{
                        nested,
                        std::move(trait),
                        target,
                        declarationCondition(parts),
                        declarationBody(parts),
                        parts.has(";")
                    });
                }
                case K::Member:
                    return appendDecl(MemberDecl{parts.keyword({"public", "private"}), needDecl(parts)});
                case K::VisibilitySection:
                    return appendDecl(VisibilityDecl{parts.keyword({"public", "private"})});
                case K::DupDecl:
                    return appendDecl(DupDecl{
                        parts.keyword({"auto", "void"}),
                        declarationCondition(parts),
                        parts.keyword({"public", "private"})
                    });
                case K::Destructor:
                    return appendDecl(DestructorDecl{
                        parts.receiver(),
                        parts.has("!"),
                        needStmt(parts),
                        parts.keyword({"public", "private"})
                    });
                default:
                    return std::get<DeclID>(errorNode(id, ASTCategory::Decl, true));
            }
        }
    };
} // namespace AOO::Frontend::detail