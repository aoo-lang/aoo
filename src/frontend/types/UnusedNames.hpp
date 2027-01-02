#pragma once

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <llvm/ADT/STLFunctionalExtras.h>

#include "builtinNames.hpp"
#include "IgnoredCode.hpp"
#include "resolve/Documentation.hpp"
#include "resolve/UnusedImportEdits.hpp"
#include "semanticTypes.hpp"

namespace AOO::Frontend {
    class UnusedNames {
        using ID = SemanticTypeID;
        using Site = DeclarationSite;
        using Key = ConstantTarget;
        using Checkpoint = llvm::function_ref<void()>;

        struct Candidate {
            std::string_view kind;
            std::string_view name;
        };
        struct Region {
            SourceRange range;
            Key owner;
        };
        struct Write {
            ExprID operation;
            std::vector<ExprID> projections;
        };
        enum class Drop { Unchecked, Trivial, Unknown, MayRun };
        struct DropFacts {
            Drop concrete = Drop::Unchecked;
            Drop definition = Drop::Unchecked;
        };
        struct Facts {
            std::map<std::size_t, std::pair<std::size_t, Write>> writes;
            std::set<std::size_t> knownWrites, reads, callCallees;
            std::map<SourceRange, DropFacts> destruction;
            std::map<SourceRange, bool> conditionalOwnership;
            std::set<std::size_t> resolvedMembers;
            std::set<std::size_t> iterables, resolvedIterables;
            std::map<Site, std::set<Symbol, SymbolOrder>> traits;
            std::map<Site, std::set<Site>> localTraits;
            SymbolTable<std::set<Site>> traitsForMember;
            SymbolTable<std::set<Site>> traitsForOperator;
        };

        const NameIndex& index;
        const std::map<FileID, FileNames>& names;
        const ProgramTypes& types;
        const GenericDefinitions* definitions;
        const Documentation& docs;
        const Interner& words;
        std::map<SourceRange, Candidate> candidates;
        std::set<SourceRange> used;
        std::map<FileID, std::vector<Region>> owners;
        std::set<Site> fixedSignatures;
        std::map<Key, SourceRange> topNames;
        std::map<SourceRange, std::set<SourceRange>> parameterArguments;
        std::map<SourceRange, std::set<SourceRange>> argumentParameters;
        std::map<Site, std::map<Symbol, SourceRange, SymbolOrder>> parameters;
        bool editorActions = false;

        inline const ProgramFile& input(FileID file) const { return *index.files.at(file); }
        inline const auto& decl(DeclarationRef ref) const { return input(ref.file).ast.decls[ref.declaration.index]; }

        static inline Key key(DeclarationRef ref) { return {ref.file, ref.declaration.index, ref.declarator}; }

        inline void candidate(SourceRange range, std::string_view kind, std::string_view name) {
            if (kind == "import" || !name.starts_with('_')) candidates.try_emplace(range, Candidate{kind, name});
        }

        inline void import(FileID file, Symbol symbol) {
            const auto& scope = index.graph.files.at(file);
            if (const auto locations = scope.importsForName.find(symbol); locations != scope.importsForName.end())
                used.insert(locations->second.begin(), locations->second.end());
        }

        inline void declaration(DeclarationRef ref, SourceRange at) {
            ref = index.graph.blockOwner(ref);
            const auto id = key(ref);
            const auto name = topNames.find(id);
            if (name == topNames.end()) return;
            const auto& regions = owners.at(at.file);
            const auto region = std::ranges::upper_bound(regions, at.begin, {}, [](const Region& item) { return item.range.begin; });
            if (region != regions.begin()) {
                const auto& inside = *std::prev(region);
                if (inside.range.end >= at.end && inside.owner == id) return;
            }
            used.insert(name->second);
        }

        inline void region(DeclarationRef ref, DeclarationRef owner) {
            owners[ref.file].push_back({decl(ref).source, key(owner)});
        }

        inline void methods(FileID file, const std::vector<DeclID>& members) {
            for (auto id : members) {
                const auto& ast = input(file).ast;
                if (const auto* wrapper = std::get_if<MemberDecl>(&ast.decls[id.index].syntax)) id = wrapper->declaration;
                if (std::holds_alternative<FunctionDecl>(ast.decls[id.index].syntax)) fixedSignatures.emplace(file, id.index);
            }
        }

        inline std::optional<DeclarationRef> typeName(FileID file, TypeID type) const {
            const auto& resolved = names.at(file);
            const auto& uses = resolved.types[type.index];
            if (uses.empty()) return {};
            const auto& identity = resolved.uses[uses.back()].target.identity;
            if (identity) if (const auto* ref = std::get_if<DeclarationRef>(&*identity)) return index.graph.blockOwner(*ref);
            return {};
        }

        inline void collectTopLevel(bool singleFile, Checkpoint check) {
            for (const auto& [file, scope] : index.graph.files) {
                if (check) check();
                auto& regions = owners[file];
                if (input(file).compilerProvided || index.cImports.translatedFiles.contains(file)) continue;
                for (const auto& [symbol, binding] : scope.names) {
                    const auto* ref = std::get_if<DeclarationRef>(&binding);
                    if (!ref || ref->file != file) continue;
                    const auto at = scope.nameSites.at(symbol);
                    const auto visibility = index.graph.visibilityOf(*ref);
                    const auto name = words.text(symbol);
                    const auto& syntax = decl(*ref).syntax;
                    topNames.try_emplace(key(*ref), at);
                    if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                        regions.push_back({vars->declarators[ref->declarator].at.source, key(*ref)});
                    } else if (!index.graph.blocks.contains({file, ref->declaration.index})) region(*ref, *ref);
                    if (!index.graph.isExported(*ref) && (!singleFile || visibility == Visibility::Private)
                        && (name != "main" || input(file).ast.module || !std::holds_alternative<FunctionDecl>(syntax)))
                        candidate(at, "declaration", name);
                    if (index.graph.isExported(*ref) && std::holds_alternative<FunctionDecl>(syntax))
                        fixedSignatures.emplace(file, ref->declaration.index);
                    if (const auto* trait = std::get_if<TraitDecl>(&syntax)) methods(file, trait->body.members);
                }
                for (const auto& [range, symbol] : scope.importBindings)
                    candidate(range, "import", symbol ? words.text(*symbol) : "*");
            }
            for (const auto& [site, members] : index.members) {
                const DeclarationRef owner{site.first, DeclID{site.second}};
                for (auto block : members.blocks) region(block, owner);
                if (index.graph.isExported(owner)) for (auto method : members.methods) {
                    const auto& fn = std::get<FunctionDecl>(decl(method).syntax);
                    if (fn.name && members.fieldVisible(fn.name->symbol, {}, words))
                        fixedSignatures.emplace(method.file, method.declaration.index);
                }
            }
            for (const auto& [file, unit] : index.files) {
                if (check) check();
                for (std::size_t id = 0; id != unit->ast.decls.size(); ++id) {
                    const auto& node = unit->ast.decls[id];
                    if (editorActions) if (const auto* fn = std::get_if<FunctionDecl>(&node.syntax)) {
                        auto& declared = parameters[{file, id}];
                        for (const auto& parameter : fn->parameters.items) if (parameter.name)
                            declared.emplace(parameter.name->symbol, parameter.name->at.source);
                    }
                    const auto* impl = std::get_if<TraitImplementationDecl>(&node.syntax);
                    if (!impl) continue;
                    methods(file, impl->body.members);
                }
            }
            for (const auto& module : index.graph.modules) for (const auto impl : module.implementations) {
                const auto& syntax = std::get<TraitImplementationDecl>(decl(impl).syntax);
                if (syntax.target) if (const auto target = typeName(impl.file, *syntax.target)) region(impl, *target);
            }
            for (auto& [file, regions] : owners) std::ranges::sort(regions, {}, &Region::range);
            for (const auto& [name, ref] : types.cExports) fixedSignatures.emplace(ref.file, ref.declaration.index);
        }

        inline bool known(const ProgramTypes& checked, ID type) const {
            return type > TypeTable::inferred && checked.table[type].form != TypeForm::DependentType
                && checked.table[type].form != TypeForm::Parameter && checked.table[type].form != TypeForm::TraitSelf
                && checked.table[type].form != TypeForm::PackElement;
        }

        class Destruction {
            const NameIndex& index;
            const ProgramTypes& types;
            std::map<ID, Drop> memo;

        public:
            inline Destruction(const NameIndex& index, const ProgramTypes& types) : index(index), types(types) {}

            inline Drop needed(ID id) {
                id = types.table.valueType(id);
                if (const auto found = memo.find(id); found != memo.end()) return found->second;
                const auto& shape = types.table[id];
                // Recursive, invalid layouts may reach this analysis during recovery.
                memo.emplace(id, Drop::Unknown);
                Drop result;
                switch (shape.form) {
                    case TypeForm::Deferred: case TypeForm::Error: case TypeForm::Auto: result = Drop::Unknown; break;
                    case TypeForm::Parameter: case TypeForm::DependentType: case TypeForm::TraitSelf:
                    case TypeForm::PackElement: result = Drop::MayRun; break;
                    case TypeForm::Function: case TypeForm::Iterator: result = Drop::MayRun; break;
                    case TypeForm::Array: result = shape.length == 0 ? Drop::Trivial : needed(shape.parts.front()); break;
                    case TypeForm::Nullable: result = needed(shape.parts.front()); break;
                    case TypeForm::Pack: result = members(shape.parts, [&](ID part) { return needed(part); }); break;
                    case TypeForm::Closure: result = members(shape.captures, [&](ID part) { return needed(part); }); break;
                    case TypeForm::Nominal: result = nominal(id, shape); break;
                    default: result = Drop::Trivial; break;
                }
                memo.at(id) = result;
                return result;
            }

        private:
            static inline Drop members(const auto& range, const auto& drop) {
                auto result = Drop::Trivial;
                for (const auto& part : range) {
                    result = std::max(result, drop(part));
                    if (result == Drop::MayRun) break;
                }
                return result;
            }

            inline Drop nominal(ID id, const SemanticType& shape) {
                if (!shape.declaration) return Drop::Unknown;
                const auto found = index.members.find(*shape.declaration);
                if (found == index.members.end()) return Drop::Unknown;
                const auto& layout = found->second;
                if (!layout.destructors.empty()) return Drop::MayRun;
                if (layout.enumeration) {
                    const auto enumeration = types.enums.find(id);
                    if (enumeration == types.enums.end()) return Drop::Unknown;
                    return members(enumeration->second.payloadTypes, [&](const auto& payload) { return needed(payload.second); });
                }
                return members(types.fieldsOf(id, layout.fields), [&](DeclarationRef field) {
                    const auto value = types.fieldTypes.find({id, field.file, field.declaration.index, field.declarator, field.fieldElement});
                    return value == types.fieldTypes.end() ? Drop::Unknown : needed(value->second);
                });
            }
        };

        inline void possibleNames(FileID file) {
            const auto& scope = index.graph.files.at(file);
            for (const auto& [at, name] : scope.importBindings) used.insert(at);
            for (const auto* bindings : {&scope.names, &index.graph.modules[scope.module.index].names})
                for (const auto& [name, binding] : *bindings)
                    if (const auto* ref = std::get_if<DeclarationRef>(&binding))
                        if (const auto at = topNames.find(key(index.graph.blockOwner(*ref))); at != topNames.end()) used.insert(at->second);
        }

        inline void discarded(FileID file, const LexResult& lexed, const ParseResult& parsed) {
            const auto& scope = index.graph.files.at(file);
            const auto mark = [&](const auto& bindings, Symbol name) {
                if (const auto found = bindings.find(name); found != bindings.end())
                    if (const auto* ref = std::get_if<DeclarationRef>(&found->second))
                        if (const auto at = topNames.find(key(index.graph.blockOwner(*ref))); at != topNames.end()) used.insert(at->second);
            };
            const auto boundary = [&](const auto& self, const CSTNode& node, bool last) -> std::optional<std::size_t> {
                if (node.leaf) return node.leaf->token + static_cast<std::size_t>(last);
                if (node.opaqueTokens) return last ? node.opaqueTokens->second : node.opaqueTokens->first;
                for (std::size_t i = 0; i != node.children.size(); ++i) {
                    const auto child = node.children[last ? node.children.size() - 1 - i : i];
                    if (auto token = self(self, parsed.nodes[child], last)) return token;
                }
                return {};
            };
            for (const auto& node : parsed.nodes) {
                if (node.kind != CSTKind::DiscardedBlock) continue;
                const auto first = boundary(boundary, node, false), end = boundary(boundary, node, true);
                if (!first || !end) continue;
                for (auto i = *first; i < *end; ++i) {
                    const auto& token = lexed.tokens[i];
                    if (token.kind != TokenKind::Identifier) continue;
                    const auto name = words.find(input(file).sourceBytes.substr(token.range.begin, token.range.end - token.range.begin));
                    if (!name) continue;
                    if (i >= *first + 2) {
                        const auto& colon = lexed.tokens[i - 1];
                        const auto& left = lexed.tokens[i - 2];
                        if (colon.range.end == token.range.begin && left.range.end == colon.range.begin && tokenText(file, colon) == ":") {
                            const auto word = tokenText(file, left);
                            if (word == "module") mark(index.graph.modules[scope.module.index].names, *name);
                            if (word != "public" && word != "private" && word != "else") continue;
                        }
                    }
                    import(file, *name);
                    mark(scope.names, *name);
                }
            }
        }

        inline void ignoredNames(const SourceFile& source, const LexResult& lexed, const ParseResult& parsed) {
            const auto file = source.id();
            const IgnoredCode code{source, lexed, parsed};
            std::optional<IgnoredNameLookup> lookup;
            const auto use = [&](std::string_view text, SourceRange at) {
                const auto name = words.find(text);
                if (!name) return;
                if (!lookup) lookup.emplace(index, names.at(file), file);
                const auto found = lookup->target(*name, at);
                if (found.status == NameStatus::Local && found.binding) used.insert(*found.binding);
                if (found.status == NameStatus::Import) import(file, *name);
                if (found.identity) if (const auto* ref = std::get_if<DeclarationRef>(&*found.identity)) declaration(*ref, at);
            };
            code.extensionNames(use);
            code.opaqueBranchNames(types, use);
        }

        inline std::string_view tokenText(FileID file, const Token& token) const {
            return input(file).sourceBytes.substr(token.range.begin, token.range.end - token.range.begin);
        }

        inline ExprID ungroup(const AST& ast, ExprID id) const {
            while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[id.index].syntax)) id = group->expression;
            return id;
        }

        inline void indexExpressions(const AST& ast, Facts& facts) const {
            for (const auto& statement : ast.stmts) {
                const auto* loop = std::get_if<ForStmt>(&statement.syntax);
                if (!loop || !loop->head) continue;
                if (const auto* head = std::get_if<IteratorFor>(&*loop->head)) facts.iterables.insert(head->iterable.index);
            }
            for (std::size_t i = 0; i != ast.exprs.size(); ++i) {
                const auto& syntax = ast.exprs[i].syntax;
                if (const auto* call = std::get_if<CallExpr>(&syntax)) facts.callCallees.insert(ungroup(ast, call->callee).index);
                std::optional<ExprID> place;
                if (const auto* assignment = std::get_if<AssignmentExpr>(&syntax)) place = assignment->left;
                if (const auto* post = std::get_if<PostfixExpr>(&syntax);
                    post && (words.text(post->operation) == "++" || words.text(post->operation) == "--")) place = post->operand;
                if (!place) continue;
                Write write{ExprID{i}, {}};
                while (place) {
                    const auto id = ungroup(ast, *place);
                    const auto& part = ast.exprs[id.index].syntax;
                    if (std::holds_alternative<NameExpr>(part) || std::holds_alternative<PathExpr>(part)) {
                        facts.writes.try_emplace(i, id.index, std::move(write));
                        break;
                    }
                    write.projections.push_back(id);
                    if (const auto* member = std::get_if<MemberExpr>(&part); member && !member->dereference) place = member->operand;
                    else if (const auto* element = std::get_if<IndexExpr>(&part); element && !element->slice) place = element->operand;
                    else place.reset();
                }
            }
        }

        inline void indexTrait(Facts& facts, Symbol name, DeclarationRef ref, std::set<Key>& active,
            std::optional<Site> local = std::nullopt) const {
            if (!active.insert(key(ref)).second) return;
            if (const auto* trait = std::get_if<TraitDecl>(&decl(ref).syntax)) {
                const Site site{ref.file, ref.declaration.index};
                if (!facts.traits.contains(site)) {
                    NameIndex::TypeMembers members;
                    NameIndex::addMembers(members, input(ref.file).ast, trait->body.members);
                    for (const auto& [member, binding] : members.names) facts.traitsForMember[member].insert(site);
                    for (auto op : members.operators)
                        if (const auto& operation = std::get<OperatorDecl>(decl(op).syntax).operation; operation.spelling)
                            facts.traitsForOperator[*operation.spelling].insert(site);
                }
                auto& bindings = facts.traits[site];
                if (local) facts.localTraits[*local].insert(site);
                else bindings.insert(name);
            } else if (const auto* alias = std::get_if<AliasDecl>(&decl(ref).syntax); alias && alias->trait) {
                const auto& ast = input(ref.file).ast;
                const auto visit = [&](const auto& self, TypeID id) -> void {
                    const auto& syntax = ast.types[id.index].syntax;
                    if (const auto* pair = std::get_if<TraitCombinationType>(&syntax)) {
                        self(self, pair->left);
                        self(self, pair->right);
                    } else if (const auto* group = std::get_if<GroupType>(&syntax)) {
                        self(self, group->type);
                    } else if (const auto child = typeName(ref.file, id)) indexTrait(facts, name, *child, active, local);
                };
                visit(visit, alias->target);
            }
            active.erase(key(ref));
        }

        inline void markTrait(FileID file, std::size_t expression, const Facts& facts, Site site, SourceRange at) {
            const auto aliases = facts.traits.find(site);
            if (aliases == facts.traits.end()) return;
            const auto& scope = index.graph.files.at(file);
            for (auto name : aliases->second) {
                if (scope.imports.contains(name)) import(file, name);
                if (const auto binding = scope.names.find(name); binding != scope.names.end())
                    if (const auto* ref = std::get_if<DeclarationRef>(&binding->second)) declaration(*ref, at);
            }
            if (facts.localTraits.empty()) return;
            const auto& resolved = names.at(file);
            if (const auto found = resolved.expressionAliasScopes.find(expression); found != resolved.expressionAliasScopes.end()) {
                for (auto alias = std::optional{found->second}; alias; alias = resolved.localAliases[*alias].parent) {
                    const auto ref = resolved.localAliases[*alias].declaration;
                    const auto traits = facts.localTraits.find({ref.file, ref.declaration.index});
                    if (traits == facts.localTraits.end() || !traits->second.contains(site)) continue;
                    const auto& aliasDecl = std::get<AliasDecl>(decl(ref).syntax);
                    if (aliasDecl.name) used.insert(aliasDecl.name->at.source);
                }
            }
        }

        inline bool fixedParameter(const FileNames::Binding& binding) const {
            const auto* owner = std::get_if<DeclID>(&binding.owner);
            const auto file = binding.name.at.source.file;
            return !owner || std::holds_alternative<OperatorDecl>(input(file).ast.decls[owner->index].syntax)
                || fixedSignatures.contains({file, owner->index});
        }

        template<typename Expression>
        inline void checkWrite(const AST& ast, const ProgramTypes& checked, Expression expression,
            Facts& facts, std::size_t root, const Write& write) const {
            const auto* operation = expression(write.operation.index);
            if (!operation || operation->type == TypeTable::deferred) return;
            const auto* origin = expression(root);
            bool builtin = origin && known(checked, origin->type) && known(checked, operation->type)
                && !operation->target && !operation->trait;
            for (auto id : write.projections) {
                const auto& syntax = ast.exprs[id.index].syntax;
                const auto* part = expression(id.index);
                if (!part || !known(checked, part->type) || part->trait) builtin = false;
                if (const auto* element = std::get_if<IndexExpr>(&syntax)) {
                    const auto* base = expression(element->operand.index);
                    if (!base || checked.table[checked.table.valueType(base->type)].form != TypeForm::Array || (part && part->target))
                        builtin = false;
                }
            }
            if (builtin) facts.knownWrites.insert(root);
            else facts.reads.insert(root);
        }

        inline bool callUsesTrait(const ExprSyntax& syntax) const {
            return std::holds_alternative<MemberExpr>(syntax) || std::holds_alternative<IndexExpr>(syntax)
                || std::holds_alternative<BinaryExpr>(syntax) || std::holds_alternative<AssignmentExpr>(syntax)
                || std::holds_alternative<PrefixExpr>(syntax) || std::holds_alternative<PostfixExpr>(syntax)
                || std::holds_alternative<ComparisonExpr>(syntax) || std::holds_alternative<IterationExpr>(syntax);
        }

        inline void typedUse(const AST& ast, std::size_t i, const TypedExpression& expression, const ProgramTypes& checked, Facts& facts,
            bool symbolic, auto lookup) {
            const auto& node = ast.exprs[i];
            const auto& syntax = node.syntax;
            if (expression.target && !facts.callCallees.contains(i) && (std::holds_alternative<NameExpr>(syntax)
                || std::holds_alternative<PathExpr>(syntax) || std::holds_alternative<MemberExpr>(syntax))) {
                const auto ref = *expression.target;
                if (std::holds_alternative<FunctionDecl>(decl(ref).syntax)) fixedSignatures.emplace(ref.file, ref.declaration.index);
            }
            if (editorActions) if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto* callee = lookup(ungroup(ast, call->callee).index);
                const auto ref = callee && callee->traitDeclaration ? callee->traitDeclaration
                    : callee && callee->target ? callee->target : expression.target;
                if (ref) if (const auto declared = parameters.find({ref->file, ref->declaration.index}); declared != parameters.end())
                    for (const auto& argument : call->arguments.items) if (argument.name) {
                        const auto name = declared->second.find(argument.name->symbol);
                        if (name == declared->second.end()) continue;
                        parameterArguments[name->second].insert(argument.name->at.source);
                        argumentParameters[argument.name->at.source].insert(name->second);
                    }
            }
            if (const auto* match = std::get_if<MatchExpr>(&syntax); match && !expression.patterns.empty()) {
                const auto* subject = lookup(match->scrutinee.index);
                const bool owned = expression.evaluatesConsumingMatch || (subject && subject->category == ValueCategory::Prvalue);
                for (const auto& pattern : expression.patterns) if (pattern.binding)
                    facts.conditionalOwnership[*pattern.binding] |= owned;
            }
            const auto mark = [&](std::optional<ID> trait) {
                if (trait) if (const auto& site = checked.table[*trait].declaration)
                    markTrait(ast.file, i, facts, *site, node.source);
            };
            const auto selected = [&](std::optional<std::size_t> instance) {
                if (instance && *instance < checked.instances.size()) mark(checked.instances[*instance].trait);
            };
            selected(expression.iterationInstance);
            selected(expression.conditionInstance);
            mark(expression.iterationTrait);
            if (facts.iterables.contains(i)) {
                if (!symbolic && (known(checked, expression.type) || expression.iterationOperator)) facts.resolvedIterables.insert(i);
                if (symbolic && !expression.iterationOperator && !facts.resolvedIterables.contains(i) && !known(checked, expression.type))
                    for (auto op : {"in", "in!"}) if (const auto name = words.find(op))
                        if (const auto found = facts.traitsForOperator.find(*name); found != facts.traitsForOperator.end())
                            for (auto site : found->second) markTrait(ast.file, i, facts, site, node.source);
            }
            if (!callUsesTrait(syntax)) return;
            if (!symbolic && known(checked, expression.type)) facts.resolvedMembers.insert(i);
            mark(expression.trait);
            mark(expression.sliceEndTrait);
            mark(expression.comparisonTrait);
            mark(expression.equalityTrait);
            selected(expression.instance);
            selected(expression.sliceEndInstance);
            selected(expression.equalityInstance);
            for (const auto& [type, equality] : expression.elementEquality) selected(equality.instance);
            if (!symbolic || expression.trait || facts.resolvedMembers.contains(i) || expression.type > TypeTable::inferred) return;
            if (const auto* member = std::get_if<MemberExpr>(&syntax); member && member->member.name) {
                if (const auto found = facts.traitsForMember.find(member->member.name->symbol); found != facts.traitsForMember.end())
                    for (auto site : found->second) markTrait(ast.file, i, facts, site, node.source);
            }
            std::optional<Symbol> operation;
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) operation = binary->operation;
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) operation = prefix->operation;
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax)) operation = postfix->operation;
            if (const auto* comparison = std::get_if<ComparisonExpr>(&syntax)) operation = comparison->operation;
            if (const auto* assignment = std::get_if<AssignmentExpr>(&syntax)) {
                auto word = words.text(assignment->operation);
                if (word != "=" && word != ":=") operation = words.find(word.substr(0, word.size() - 1));
            }
            if (operation) if (const auto found = facts.traitsForOperator.find(*operation); found != facts.traitsForOperator.end())
                for (auto site : found->second) markTrait(ast.file, i, facts, site, node.source);
        }

        template<typename Expressions, typename Lookup>
        inline void checkedScope(const AST& ast, const ProgramTypes& checked, const Expressions& expressions, const Lookup& lookup,
            const std::vector<TypedBinding>& bindings, Facts& facts, Destruction& destruction, bool symbolic) {
            const auto visit = [&](std::size_t i, const TypedExpression& expression) {
                typedUse(ast, i, expression, checked, facts, symbolic, lookup);
                if (const auto write = facts.writes.find(i); write != facts.writes.end()) {
                    const auto root = write->second.first;
                    if (!symbolic || (!facts.knownWrites.contains(root) && !facts.reads.contains(root)))
                        checkWrite(ast, checked, lookup, facts, root, write->second.second);
                }
            };
            if constexpr (std::is_same_v<Expressions, FileExpressions>) {
                for (std::size_t i = 0; i != expressions.size(); ++i) visit(i, expressions[i]);
            } else for (const auto& [i, expression] : expressions) visit(i, expression);
            for (const auto& binding : bindings) {
                if (symbolic && definitions->ownedPackElements.contains(binding.site)) continue;
                auto& info = facts.destruction[binding.site];
                auto& drop = symbolic ? info.definition : info.concrete;
                drop = std::max(drop, destruction.needed(binding.type));
            }
        }

        inline void typeFacts(const ProgramTypes& checked, std::map<FileID, Facts>& facts, bool symbolic, Checkpoint check) {
            Destruction destruction(index, checked);
            const auto loops = [&](FileID file, const auto& statements, const auto& expression, Facts& state) {
                const auto& ast = input(file).ast;
                for (const auto& [id, statement] : statements) {
                    const auto* loop = std::get_if<ForStmt>(&ast.stmts[id].syntax);
                    if (!loop || !loop->head) continue;
                    const auto* head = std::get_if<IteratorFor>(&*loop->head);
                    if (!head || !head->name) continue;
                    const auto* source = expression(head->iterable.index);
                    const auto form = source ? checked.table[checked.table.valueType(source->type)].form : TypeForm::Deferred;
                    // A built-in range yields the address of a fresh item in its iterator frame.
                    const bool range = form == TypeForm::Range || form == TypeForm::InclusiveRange;
                    state.conditionalOwnership[head->name->at.source] |= !statement.runtimePack && (range || !statement.iterationView);
                }
            };
            if (!symbolic) for (auto& [file, state] : facts) {
                if (check) check();
                const auto& typed = checked.files.at(file);
                const auto expression = [&](std::size_t i) { return &typed.expressions[i]; };
                checkedScope(input(file).ast, checked, typed.expressions, expression,
                    typed.declarations, state, destruction, false);
                loops(file, typed.statements, expression, state);
            }
            const auto checkInstance = [&](FileID file, const auto& instance) {
                const auto found = facts.find(file);
                if (found == facts.end()) return;
                const auto expression = [&](std::size_t i) -> const TypedExpression* {
                    const auto entry = instance.expressions.find(i);
                    return entry == instance.expressions.end() ? nullptr : &entry->second;
                };
                checkedScope(input(file).ast, checked, instance.expressions, expression,
                    instance.declarations, found->second, destruction, symbolic);
                loops(file, instance.statements, expression, found->second);
            };
            if (symbolic) for (auto i : definitions->bodies) {
                if (check) check();
                const auto& instance = checked.instances[i];
                checkInstance(instance.source.file, instance);
            }
            else for (const auto& instance : checked.instances) {
                if (check) check();
                checkInstance(instance.source.file, instance);
                for (const auto& [path, expansion] : instance.expansions) checkInstance(instance.source.file, expansion);
            }
            if (!symbolic) for (const auto& [site, expansion] : checked.fileExpansions) checkInstance(site.first, expansion);
            if (symbolic) for (const auto& [site, element] : definitions->ownedPackElements)
                if (auto found = facts.find(site.file); found != facts.end())
                    found->second.destruction[site].definition = destruction.needed(element);
        }

        inline bool builtinWrite(const NameUse& use, const Facts& facts) const {
            const auto* id = std::get_if<ExprID>(&use.node);
            return id && facts.knownWrites.contains(id->index) && !facts.reads.contains(id->index);
        }

        inline bool ownsValue(const FileNames::Binding& binding, const Facts& facts) const {
            if (const auto ownership = facts.conditionalOwnership.find(binding.name.at.source); ownership != facts.conditionalOwnership.end())
                return ownership->second;
            if (binding.kind == "loop-variable") {
                const auto file = binding.name.at.source.file;
                const auto& ast = input(file).ast;
                const auto& resolved = names.at(file);
                const auto* id = std::get_if<StmtID>(&binding.owner);
                const auto* loop = id ? std::get_if<ForStmt>(&ast.stmts[id->index].syntax) : nullptr;
                const auto* head = loop && loop->head ? std::get_if<IteratorFor>(&*loop->head) : nullptr;
                if (head) {
                    auto iterable = ungroup(ast, head->iterable);
                    if (const auto* grant = std::get_if<PostfixExpr>(&ast.exprs[iterable.index].syntax);
                        grant && words.text(grant->operation) == "!") iterable = ungroup(ast, grant->operand);
                    for (const auto use : resolved.expressions[iterable.index]) {
                        const auto& target = resolved.uses[use].target;
                        if (target.kind == "pack" && target.binding && std::ranges::any_of(resolved.bindings, [&](const auto& parameter) {
                            return parameter.kind == "runtime-parameter" && parameter.name.at.source == *target.binding;
                        })) return false;
                    }
                }
            }
            return binding.ownsValue && binding.kind != "match-payload";
        }

        static inline std::vector<SourceRange> parameterizedRegions(const AST& ast) {
            std::vector<SourceRange> implementationParameters;
            for (const auto& type : ast.types) if (std::holds_alternative<ImplementationParameterType>(type.syntax))
                implementationParameters.push_back(type.source);
            std::ranges::sort(implementationParameters);
            std::vector<SourceRange> ranges;
            const auto packed = [](const Parameters& parameters) { return std::ranges::any_of(parameters.items, &Parameter::pack); };
            for (const auto& node : ast.decls) {
                const auto add = [&](bool generic) { if (generic) ranges.push_back(node.source); };
                if (const auto* fn = std::get_if<FunctionDecl>(&node.syntax)) add(fn->comptimeParameters || packed(fn->parameters));
                else if (const auto* op = std::get_if<OperatorDecl>(&node.syntax)) add(op->comptimeParameters || packed(op->parameters));
                else if (const auto* type = std::get_if<TypeDecl>(&node.syntax)) add(type->parameters.has_value());
                else if (const auto* type = std::get_if<EnumDecl>(&node.syntax)) add(type->parameters.has_value());
                else if (const auto* trait = std::get_if<TraitDecl>(&node.syntax)) add(trait->parameters.has_value());
                else if (const auto* impl = std::get_if<TraitImplementationDecl>(&node.syntax); impl && impl->target) {
                    const auto target = ast.types[impl->target->index].source;
                    const auto first = std::ranges::lower_bound(implementationParameters, target.begin, {}, &SourceRange::begin);
                    add(first != implementationParameters.end() && first->end <= target.end);
                } else if (const auto* vars = std::get_if<VariableDecl>(&node.syntax)) {
                    for (const auto& variable : vars->declarators) if (variable.comptimeParameters) ranges.push_back(variable.at.source);
                }
            }
            std::ranges::sort(ranges);
            std::vector<SourceRange> merged;
            for (auto range : ranges) {
                if (merged.empty() || merged.back().end < range.begin) merged.push_back(range);
                else merged.back().end = std::max(merged.back().end, range.end);
            }
            return merged;
        }

        static inline std::optional<TypeID> writtenType(const AST& ast, const FileNames::Binding& binding) {
            const auto same = [&](const auto& item) { return item.name && item.name->at.source == binding.name.at.source; };
            const auto typeOf = [&](const auto& items) -> std::optional<TypeID> {
                const auto item = std::ranges::find_if(items, same);
                return item == items.end() ? std::nullopt : item->type;
            };
            if (const auto* id = std::get_if<DeclID>(&binding.owner)) {
                const auto& node = ast.decls[id->index].syntax;
                if (const auto* vars = std::get_if<VariableDecl>(&node)) return vars->type;
                if (const auto* fn = std::get_if<FunctionDecl>(&node)) return typeOf(fn->parameters.items);
                if (const auto* op = std::get_if<OperatorDecl>(&node)) return typeOf(op->parameters.items);
            } else if (const auto* id = std::get_if<StmtID>(&binding.owner)) {
                const auto& node = ast.stmts[id->index].syntax;
                if (const auto* branch = std::get_if<IfStmt>(&node); branch && same(branch->head)) return branch->head.type;
                if (const auto* loop = std::get_if<ForStmt>(&node); loop && loop->head) {
                    if (const auto* head = std::get_if<IteratorFor>(&*loop->head); head && same(*head)) return head->type;
                    if (const auto* head = std::get_if<ConditionHead>(&*loop->head); head && same(*head)) return head->type;
                }
            } else if (const auto* id = std::get_if<ExprID>(&binding.owner)) {
                const auto& node = ast.exprs[id->index].syntax;
                if (const auto* branch = std::get_if<IfExpr>(&node); branch && same(branch->head)) return branch->head.type;
                if (const auto* lambda = std::get_if<LambdaExpr>(&node))
                    return binding.kind == "capture" ? typeOf(lambda->captures.items) : typeOf(lambda->parameters.items);
            }
            return {};
        }

        inline bool trivialWrittenType(const AST& ast, TypeID id) const {
            const auto& type = ast.types[id.index].syntax;
            if (const auto* builtin = std::get_if<BuiltinType>(&type)) return words.text(builtin->spelling) != "auto";
            if (const auto* named = std::get_if<NamedType>(&type))
                return named->name && !named->cRoot && !named->arguments && detail::isPrimitiveTypeName(words.text(named->name->symbol));
            if (std::holds_alternative<SliceType>(type)) return true;
            if (const auto* group = std::get_if<GroupType>(&type)) return trivialWrittenType(ast, group->type);
            if (const auto* qualifier = std::get_if<QualifierType>(&type)) {
                if (words.text(qualifier->qualifier) == "*") return true;
                if (const auto* inner = std::get_if<TypeID>(&qualifier->type)) return trivialWrittenType(ast, *inner);
            }
            return false;
        }

        inline bool trivialDestruction(const AST& ast, const FileNames::Binding& binding, const Facts& facts,
            const std::vector<SourceRange>& generic) const {
            const auto at = binding.name.at.source;
            if (const auto found = facts.destruction.find(at); found != facts.destruction.end()) {
                const auto [concrete, definition] = found->second;
                if (concrete == Drop::MayRun || definition == Drop::MayRun) return false;
                const auto scope = std::ranges::lower_bound(generic, at.end, {}, &SourceRange::end);
                const bool parameterized = scope != generic.end() && scope->begin <= at.begin;
                if (!parameterized && concrete == Drop::Trivial) return true;
                if (definition == Drop::Trivial) return true;
            }
            const auto written = writtenType(ast, binding);
            return written && trivialWrittenType(ast, *written);
        }

        inline void markUses(FileID file, Facts& facts, bool editor, std::map<SourceRange, std::vector<SourceRange>>& references) {
            const auto& unit = input(file);
            const auto& resolved = names.at(file);
            std::set<SourceRange> owned;
            for (const auto& binding : resolved.bindings) {
                if (ownsValue(binding, facts) && binding.kind != "capture")
                    owned.insert(binding.name.at.source);
            }
            if (resolved.unknownNames || !unit.syntaxErrors.empty()) possibleNames(file);
            used.insert(resolved.possiblyUsedBindings.begin(), resolved.possiblyUsedBindings.end());
            if (const auto imported = docs.importedNames.find(file); imported != docs.importedNames.end())
                for (auto name : imported->second) import(file, name);
            for (const auto& use : resolved.uses) {
                if (const auto* id = std::get_if<DeclID>(&use.node);
                    id && std::holds_alternative<ImportDecl>(unit.ast.decls[id->index].syntax) && use.target.status != NameStatus::Local) continue;
                if (use.name && use.target.binding && use.target.status == NameStatus::Import) import(file, *use.name);
                if (use.target.binding && use.target.status == NameStatus::Local) {
                    if (editor) references[*use.target.binding].push_back(use.range);
                    if (!owned.contains(*use.target.binding) || !builtinWrite(use, facts)) used.insert(*use.target.binding);
                }
                if (use.target.identity) if (const auto* ref = std::get_if<DeclarationRef>(&*use.target.identity)) {
                    const auto& syntax = decl(*ref).syntax;
                    const auto* variables = std::get_if<VariableDecl>(&syntax);
                    if (!variables || variables->declarators[ref->declarator].comptimeParameters || !builtinWrite(use, facts))
                        declaration(*ref, use.range);
                    if (std::holds_alternative<FunctionDecl>(syntax)) {
                        const auto* id = std::get_if<ExprID>(&use.node);
                        if (id && !facts.callCallees.contains(id->index)) fixedSignatures.emplace(ref->file, ref->declaration.index);
                    }
                }
            }
        }

        inline void localCandidates(FileID file, const Facts& facts, bool editor, const std::map<SourceRange, std::vector<SourceRange>>& references,
            std::map<SourceRange, DiagnosticFix>& fixes) {
            const auto& resolved = names.at(file);
            const auto& ast = input(file).ast;
            const auto generic = parameterizedRegions(ast);
            std::set<std::string, std::less<>> spellings;
            if (editor) {
                for (const auto& binding : resolved.bindings) spellings.emplace(words.text(binding.name.symbol));
                for (const auto* bindings : {&index.graph.files.at(file).names, &index.graph.files.at(file).imports})
                    for (const auto& [name, target] : *bindings) spellings.emplace(words.text(name));
            }
            for (const auto& binding : resolved.bindings) {
                const auto at = binding.name.at.source;
                const auto name = words.text(binding.name.symbol);
                const auto kind = binding.kind;
                if (kind == "alias") candidate(at, "declaration", name);
                else if (kind == "runtime-parameter" || kind == "variable" || kind == "destructuring" || kind == "capture" || kind == "constant"
                    || kind == "match-payload" || kind == "unwrap" || kind == "loop-variable") {
                    if (kind == "runtime-parameter" && fixedParameter(binding)) continue;
                    if (ownsValue(binding, facts) && !trivialDestruction(ast, binding, facts, generic)) continue;
                    candidate(at, kind == "runtime-parameter" ? "parameter" : "variable", name);
                    if (!editor || used.contains(at) || name.starts_with('_')) continue;
                    const auto renamed = "_" + std::string(name);
                    if (spellings.contains(renamed)) continue;
                    const auto named = parameterArguments.find(at);
                    if (named != parameterArguments.end() && std::ranges::any_of(named->second, [&](SourceRange argument) {
                        return argument.file != file || argumentParameters.at(argument).size() != 1;
                    })) continue;
                    auto replacement = renamed;
                    if (kind == "destructuring") if (const auto* stmt = std::get_if<StmtID>(&binding.owner)) {
                        const auto* destructure = std::get_if<DestructuringStmt>(&input(file).ast.stmts[stmt->index].syntax);
                        if (destructure && !destructure->positional && std::ranges::any_of(destructure->bindings, [&](const auto& slot) {
                            const auto* plain = std::get_if<SpelledName>(&slot);
                            return plain && plain->at.source == at;
                        })) replacement += " = " + std::string(name);
                    }
                    if (kind == "capture") if (const auto* expr = std::get_if<ExprID>(&binding.owner)) {
                        const auto* lambda = std::get_if<LambdaExpr>(&input(file).ast.exprs[expr->index].syntax);
                        if (lambda && std::ranges::any_of(lambda->captures.items, [&](const auto& capture) {
                            return capture.name && capture.name->at.source == at && !capture.initializer;
                        })) replacement = "auto " + renamed + " = " + std::string(name);
                    }
                    DiagnosticFix fix{"Prefix " + diagnosticCode(name) + " with an underscore", {{at, replacement}}, true};
                    if (const auto alternatives = resolved.equivalentBindings.find(at); alternatives != resolved.equivalentBindings.end())
                        for (auto site : alternatives->second) fix.edits.push_back({site, renamed});
                    if (named != parameterArguments.end())
                        for (auto argument : named->second) fix.edits.push_back({argument, renamed});
                    if (const auto sites = references.find(at); sites != references.end())
                        for (auto site : sites->second)
                            if (site != at) fix.edits.push_back({site, renamed});
                    fixes.emplace(at, std::move(fix));
                }
            }
        }

        inline void importFixes(FileID file, std::map<SourceRange, DiagnosticFix>& fixes,
            std::map<SourceRange, DiagnosticFix>& allFixes) const {
            const auto& unit = input(file);
            const auto& scope = index.graph.files.at(file);
            UnusedImportEdits editor(words, unit.sourceBytes);
            std::vector<DiagnosticEdit> all;
            std::optional<SourceRange> first;
            for (auto id : unit.ast.declarations) {
                const auto& node = unit.ast.decls[id.index];
                const auto* import = std::get_if<ImportDecl>(&node.syntax);
                if (!import) continue;
                std::set<SourceRange> unused;
                for (auto it = scope.importBindings.lower_bound({file, node.source.begin, node.source.begin});
                    it != scope.importBindings.end() && it->first.begin < node.source.end; ++it) {
                    const auto at = it->first;
                    if (used.contains(at)) continue;
                    if (auto edit = editor.make(node, *import, {at})) {
                        const auto spelling = it->second ? words.text(*it->second) : "*";
                        fixes.emplace(at, DiagnosticFix{"Remove unused import " + diagnosticCode(spelling), {std::move(*edit)}, true});
                    }
                    unused.insert(at);
                }
                if (unused.empty()) continue;
                auto edit = editor.make(node, *import, unused);
                if (!edit) return;
                if (!first) first = *unused.begin();
                all.push_back(std::move(*edit));
            }
            if (first) allFixes.emplace(*first, DiagnosticFix{"Remove all unused imports", std::move(all), false, true});
        }

    public:
        inline UnusedNames(const NameIndex& index, const std::map<FileID, FileNames>& names, const ProgramTypes& types,
            const GenericDefinitions* definitions, const Documentation& docs, const Interner& words) :
            index(index), names(names), types(types), definitions(definitions), docs(docs), words(words) {}

        inline void check(bool editor, bool singleFile, std::vector<Diagnostic>& output, auto&& syntax, Checkpoint checkpoint) {
            editorActions = editor;
            collectTopLevel(singleFile, checkpoint);
            std::map<FileID, Facts> facts;
            for (const auto& [file, unit] : index.files) {
                if (checkpoint) checkpoint();
                if (unit->compilerProvided || index.cImports.translatedFiles.contains(file)) continue;
                auto& state = facts[file];
                indexExpressions(unit->ast, state);
                const auto& scope = index.graph.files.at(file);
                for (const auto* bindings : {&scope.imports, &scope.names})
                    for (const auto& [name, binding] : *bindings)
                        if (const auto* ref = std::get_if<DeclarationRef>(&binding)) {
                            std::set<Key> active;
                            indexTrait(state, name, *ref, active);
                        }
                for (const auto& alias : names.at(file).localAliases) {
                    std::set<Key> active;
                    indexTrait(state, alias.name, alias.declaration, active, Site{file, alias.declaration.declaration.index});
                }
            }
            typeFacts(types, facts, false, checkpoint);
            if (definitions) typeFacts(definitions->types, facts, true, checkpoint);
            for (const auto& file : syntax) {
                discarded(file.source.id(), file.lexed, file.parsed);
                ignoredNames(file.source, file.lexed, file.parsed);
            }
            std::map<SourceRange, std::vector<SourceRange>> references;
            for (auto& [file, state] : facts) {
                if (checkpoint) checkpoint();
                markUses(file, state, editor, references);
            }
            std::map<SourceRange, DiagnosticFix> fixes;
            std::map<SourceRange, DiagnosticFix> allFixes;
            for (const auto& [file, state] : facts) {
                if (checkpoint) checkpoint();
                localCandidates(file, state, editor, references, fixes);
                if (editor) importFixes(file, fixes, allFixes);
            }
            for (const auto& [at, candidate] : candidates) {
                if (used.contains(at)) continue;
                Diagnostic diagnostic{"unused." + std::string(candidate.kind),
                    "The " + std::string(candidate.kind) + " " + diagnosticCode(candidate.name) + " is never used.",
                    at, {}, DiagnosticSeverity::Warning};
                if (const auto fix = fixes.find(at); fix != fixes.end()) diagnostic.fixes.push_back(std::move(fix->second));
                if (const auto fix = allFixes.find(at); fix != allFixes.end()) diagnostic.fixes.push_back(std::move(fix->second));
                output.push_back(std::move(diagnostic));
            }
        }
    };
} // namespace AOO::Frontend