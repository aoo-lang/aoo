#pragma once

#include "Declarations.hpp"
#include "DocumentSyntax.hpp"

namespace AOO::LSP {
    struct ResolvedNavigation {
        using Kind = SymbolKind;
        using Entry = Declarations::Entry;
        using Site = Declarations::Site;
        inline ResolvedNavigation(const Declarations& declarations, SourceLocations& locations, const Boot::AnalysisSession::Syntax& syntax, bool markdown) :
            declarations(declarations),
            locations(locations),
            session(declarations.session),
            document(syntax),
            parsed(syntax.parsed),
            ast(session.index->files.at(syntax.source.id())->ast),
            names(session.resolved.at(ast.file)),
            result{syntax.source, markdown, locations.uris.at(ast.file)} {
            for (const auto& token : syntax.lexed.tokens) {
                if (token.kind == Frontend::TokenKind::End) continue;
                const bool name = token.kind == Frontend::TokenKind::Identifier || token.kind == Frontend::TokenKind::CompilerIdentifier || token.kind == Frontend::TokenKind::Label;
                result.tokens.push_back({token.range, name, token.kind});
            }
        }

    protected:
        const Declarations& declarations;
        SourceLocations& locations;
        const Boot::AnalysisSession& session;
        const Boot::AnalysisSession::Syntax& document;
        const Frontend::ParseResult& parsed;
        const Frontend::AST& ast;
        const Frontend::FileNames& names;
        Navigation result;

        inline bool addItem(Frontend::SourceRange at, const Entry& entry, bool declaration = false) {
            if (at.begin >= at.end) return false;
            Navigation::Item item{at, entry.kind};
            if (!declaration || entry.kind != Kind::Operator) {
                const auto path = session.sources.file(entry.name.file).path();
                if (path != "<literal-code>" || locations.primary.starts_with("untitled:")) {
                    // Both stages already own the source. Serialize local ranges only on demand.
                    if (entry.name.file == ast.file && !session.imports.origin(entry.name)) item.definition = entry.name;
                    else item.definition = locations.location(entry.name, true);
                }
            }
            return result.items.try_emplace(at.begin, std::move(item)).second;
        }

        inline void referenceTarget(Frontend::SourceRange at, Frontend::SourceRange target, bool topLevel = false) {
            auto& references = result.referencesByDefinition[target];
            if (target.file == ast.file) {
                references.insert(target);
                result.referenceSites.try_emplace(target.begin, Navigation::ReferenceSite{target, {target}, topLevel});
            }
            references.insert(at);
            auto& site = result.referenceSites.try_emplace(at.begin, Navigation::ReferenceSite{at, {}, topLevel}).first->second;
            if (std::ranges::none_of(site.targets, [&](Frontend::SourceRange declared) { return declared == target; }))
                site.targets.push_back(target);
        }

        template<class Visit>
        inline void visitAliases(const Frontend::SymbolTable<Frontend::ModuleBinding>& targets, const Frontend::SymbolTable<Frontend::SourceRange>& sites, Visit visit) {
            for (const auto& [name, at] : sites) {
                if (at.file != ast.file || result.items.contains(at.begin) || session.graph.files.at(ast.file).uses.contains(at.begin)) continue;
                if (declarations.text(at) != session.names.text(name)) continue;
                visit(at, targets.at(name));
            }
        }

    public:
        // Only a binding the resolver settled without a receiver, overload
        // selection or pattern refinement is useful before type checking.
        inline Navigation ordinaryNames() && {
            // One spelling can do two jobs. In {port} the local use shares a
            // range with the field, and in obj.(field) with a member handle.
            // Neither the winning definition nor its highlight group is final.
            std::set<std::size_t> deferred;
            for (const auto& use : names.uses)
                if (use.target.status == Frontend::NameStatus::Deferred) deferred.insert(use.range.begin);
            for (const auto& node : ast.exprs)
                if (const auto* lambda = std::get_if<Frontend::LambdaExpr>(&node.syntax))
                    for (const auto& capture : lambda->captures.items)
                        if (!capture.initializer && capture.name) deferred.insert(capture.name->at.source.begin);
            std::set<Frontend::SourceRange> incomplete;
            if (!deferred.empty()) {
                for (const auto& use : names.uses) {
                    if (!deferred.contains(use.range.begin)) continue;
                    if (const auto* entry = declarations.find(use.target); entry && entry->topLevel)
                        incomplete.insert(entry->name);
                }
            }
            const auto record = [&](Frontend::SourceRange at, const Entry* entry, bool declaration) {
                if (!entry || deferred.contains(at.begin) || incomplete.contains(entry->name)) return;
                switch (entry->kind) {
                    case Kind::Function: case Kind::Struct: case Kind::Enum: case Kind::Interface:
                    case Kind::Type: case Kind::TypeParameter: case Kind::Constant: case Kind::Mutable:
                        break;
                    default: return;
                }
                if (!addItem(at, *entry, declaration)) return;
                if (entry->topLevel) referenceTarget(at, entry->name, true);
                // A match payload can acquire its mutability from the scrutinee.
                if (!entry->type && (entry->kind == Kind::Constant || entry->kind == Kind::Mutable)) return;
                result.highlights.emplace(at.begin, Navigation::Highlight{at, entry->kind, false, false, declaration});
            };
            for (auto it = declarations.sites.lower_bound({ast.file, 0}); it != declarations.sites.end() && it->first.first == ast.file; ++it)
                record(it->second.name, &it->second, true);
            const auto& scope = session.graph.files.at(ast.file);
            const auto alias = [&](Frontend::SourceRange at, const auto& binding) { record(at, declarations.find(binding), true); };
            visitAliases(scope.imports, scope.importSites, alias);
            visitAliases(scope.names, scope.nameSites, alias);
            for (const auto& use : names.uses) {
                const auto& target = use.target;
                if ((target.status != Frontend::NameStatus::Local && target.status != Frontend::NameStatus::Declaration
                    && target.status != Frontend::NameStatus::Import) || !use.name || target.kind == "named-argument"
                    || target.kind == "operator" || target.kind == "field" || target.kind == "current-module") continue;
                if (const auto* id = std::get_if<Frontend::ExprID>(&use.node)) {
                    const auto& expr = ast.exprs[id->index].syntax;
                    if (std::holds_alternative<Frontend::MemberExpr>(expr) || std::holds_alternative<Frontend::LambdaExpr>(expr)) continue;
                }
                record(use.range, declarations.find(target), false);
            }
            DocumentSyntax{document, result, {}, names}.buildNames();
            return std::move(result);
        }
    };
} // namespace AOO::LSP