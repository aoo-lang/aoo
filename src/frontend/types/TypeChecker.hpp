#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "GenericFunction.hpp"
#include "IntegerCoverage.hpp"
#include "IntegerValue.hpp"
#include "LiteralEvaluator.hpp"
#include "LiteralTyper.hpp"
#include "TargetLayouts.hpp"
#include "resolve/NameIndex.hpp"
#include "semanticTypes.hpp"

namespace AOO {
    struct TypeChecker {
        const NameIndex& index;
        const std::map<FileID, FileNames>& names;
        const Interner& interner;

        inline TypeChecker(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner) :
            index(index),
            names(names),
            interner(interner)
        {}

        inline ProgramTypes check() {
            for (const auto& [file, input] : index.files) {
                result.files[file].expressions.resize(input->ast.exprs.size());
                literalSubtrees[file].resize(input->ast.exprs.size());
                auto& uses = parameterUses[file];
                for (const auto& name : names.at(file).uses)
                    if (name.target.kind == "comptime-parameter" && name.target.binding) uses.push_back(&name);
                std::ranges::sort(uses, {}, [](const NameUse* name) { return name->range.begin; });
                for (const auto& node : input->ast.stmts) {
                    if (const auto* branch = std::get_if<IfStmt>(&node.syntax))
                        indexGuard(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                }
                for (const auto& node : input->ast.exprs) {
                    if (const auto* branch = std::get_if<IfExpr>(&node.syntax))
                        indexGuard(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                    const auto* prefix = std::get_if<PrefixExpr>(&node.syntax);
                    if (!prefix) continue;
                    const auto op = interner.text(prefix->operation);
                    if (op != "&" && op != "~") continue;
                    const auto* root = placeBinding(file, prefix->operand);
                    if (root && root->target.binding) {
                        const auto at = *root->target.binding;
                        exposures[{at.file, at.begin}].push_back(node.source);
                    }
                }
                std::ranges::sort(
                    guards[file],
                    [](const Guard& a, const Guard& b) {
                        return a.arm.begin < b.arm.begin || (a.arm.begin == b.arm.begin && a.arm.end > b.arm.end);
                    }
                );
                for (std::size_t d = 0; d < input->ast.decls.size(); ++d) {
                    const auto* vars = std::get_if<VariableDecl>(&input->ast.decls[d].syntax);
                    if (!vars) continue;
                    for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                        const auto& item = vars->declarators[i];
                        if (item.name && item.comptimeParameters)
                            parametricBindings.emplace(Site{file, item.name->at.source.begin}, DeclarationRef{file, DeclID{d}, i});
                    }
                }
                for (const auto& stmt : input->ast.stmts) {
                    const auto* block = std::get_if<BlockStmt>(&stmt.syntax);
                    if (!block) continue;
                    for (auto child : block->statements) {
                        const auto& item = input->ast.stmts[child.index];
                        const auto* decl = std::get_if<DeclarationStmt>(&item.syntax);
                        if (!decl) continue;
                        const auto* alias = std::get_if<AliasDecl>(&input->ast.decls[decl->declaration.index].syntax);
                        if (alias && alias->trait)
                            localTraits[file].emplace_back(SourceRange{file, item.source.end, stmt.source.end}, DeclarationRef{file, decl->declaration});
                    }
                }
                for (const auto& node : input->ast.types)
                    if (const auto* qual = std::get_if<QualifierType>(&node.syntax); qual && interner.text(qual->qualifier) == "!")
                        warnExplicitMutableVoid(file, qual->type, node.source);
            }
            for (const auto& [owner, members] : index.members) {
                for (const auto& [name, member] : members.names)
                    if (const auto* ref = identityOf(member)) owners.emplace(Site{ref->file, ref->declaration.index}, owner);
                for (auto ref : members.destructors) {
                    owners.emplace(Site{ref.file, ref.declaration.index}, owner);
                    if (ref != members.destructors.front()) fail(ast(ref.file).decls[ref.declaration.index].source, "own.duplicate-destructor", "This type already declares a destructor.");
                }
                for (auto ref : members.duplications)
                    if (ref != members.duplications.front()) fail(ast(ref.file).decls[ref.declaration.index].source, "own.duplicate-dup", "This type already declares a dup mode.");
                std::optional<DeclarationRef> condition;
                const auto complement = findOperator(members.operators, "!", 1, 0);
                for (auto ref : members.operators) {
                    owners.emplace(Site{ref.file, ref.declaration.index}, owner);
                    const auto& op = operatorDecl(ref);
                    if (!op.operation.spelling || interner.text(*op.operation.spelling) != "if") continue;
                    const auto at = op.operation.at.source;
                    if (condition) fail(at, "type.condition-duplicate", "The type already declares op if.");
                    else condition = ref;
                    if (complement) fail(at, "type.condition-operator", "A type cannot declare both op if and op!.");
                    if (op.parameters.items.size() != 1 || !op.parameters.items.front().receiver)
                        fail(at, "type.condition-receiver", "op if takes exactly one self receiver.");
                    if (
                        op.result
                        && std::holds_alternative<BuiltinType>(ast(ref.file).types[op.result->index].syntax)
                        && type(ref.file, *op.result) != result.table.primitive("bool")
                    )
                        fail(at, "type.condition-result", "op if must return bool.");
                }
            }
            collectTraits();
            for (const auto& [owner, members] : index.members) {
                const auto& node = ast(owner.first).decls[owner.second].syntax;
                const auto* r = std::get_if<TypeDecl>(&node);
                const auto& params = r ? r->parameters : std::get<EnumDecl>(node).parameters;
                if (params) collectParameters(owner, *params, typeParameters);
                if (const auto found = typeParameters.find(owner); found != typeParameters.end()) for (auto block : members.blocks) {
                    const auto& syntax = ast(block.file).decls[block.declaration.index].syntax;
                    const auto* record = std::get_if<TypeDecl>(&syntax);
                    const auto& list = record ? record->parameters : std::get<EnumDecl>(syntax).parameters;
                    if (!list || list->items.size() != found->second.parameters.size()) continue;
                    for (std::size_t i = 0; i < list->items.size(); ++i)
                        if (const auto& name = list->items[i].name) global.bindings.emplace(Site{block.file, name->at.source.begin}, found->second.parameters[i]);
                }
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) collectGeneric(file, id);
            for (const auto& [site, owner] : owners) collectGeneric(site.first, DeclID{site.second});
            for (const auto& [site, members] : index.members)
                for (auto impl : members.implementations) indexImplementation(impl, declarationType({site.first, DeclID{site.second}}));
            for (const auto& module : index.graph.modules)
                for (auto impl : module.implementations) {
                    const auto& decl = std::get<TraitImplementationDecl>(ast(impl.file).decls[impl.declaration.index].syntax);
                    if (decl.target && !collectGenericImplementation(impl, *decl.target)) indexImplementation(impl, type(impl.file, *decl.target));
                }
            // The identities of all implementations must be visible before a use
            // in a trait argument, alias or target type can test a constraint.
            collectingImplementations = false;
            for (const auto& [params, args, at, trait] : pendingRequirements)
                if (!requirements(*params, args, at) && trait != deferred) rejectedTypes.insert(trait);
            for (const auto& [owner, at] : pendingTypes)
                if (!permittedType(owner, at)) rejectedTypes.insert(owner);
            pendingRequirements.clear();
            pendingTypes.clear();
            for (auto& [site, generic] : generics) {
                const auto& fn = std::get<FunctionDecl>(ast(site.first).decls[site.second].syntax);
                if (!owners.contains(site)) generic.signature = signature(site.first, fn.result, fn.parameters, TypeForm::Closure);
            }
            for (const auto& [owner, params] : typeParameters) {
                const auto& members = index.members.at(owner);
                for (auto ref : members.duplications) {
                    const auto& d = std::get<DupDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                    if (!d.condition) continue;
                    const auto& tree = ast(ref.file);
                    const auto at = tree.exprs[d.condition->expression.index].source;
                    for (std::size_t i = 0; i < tree.exprs.size(); ++i) {
                        if (tree.exprs[i].source.begin < at.begin || tree.exprs[i].source.end > at.end) continue;
                        const auto q = dupQuery(ref.file, ExprID{i});
                        if (!q) continue;
                        const auto* e = std::get_if<ExprID>(&q->first);
                        const auto* target = e ? identity(use(ref.file, *e)) : nullptr;
                        if (target && target->file == owner.first && target->declaration.index == owner.second && circularDup.emplace(ref.file, i).second)
                            fail(tree.exprs[i].source, "own.dup-cycle", "This condition depends on the dup mode it defines.");
                    }
                }
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, false);
            validateDefaults();
            for (const auto& [site, generic] : generics)
                checkGenericParameters(site.first, std::get<FunctionDecl>(ast(site.first).decls[site.second].syntax).parameters);
            for (const auto& [site, owner] : owners) {
                if (!typeParameters.contains(owner) || generics.contains(site)) continue;
                if (const auto* method = std::get_if<FunctionDecl>(&ast(site.first).decls[site.second].syntax))
                    checkGenericParameters(site.first, method->parameters);
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, true);
            std::set<ID> inspected, visiting;
            for (const auto& [owner, members] : index.members) {
                const auto value = declarationType({owner.first, DeclID{owner.second}});
                if (value == deferred || value == error) continue;
                checkLayout(value, inspected, visiting);
            }
            for (std::size_t i = 0; i < result.instances.size(); ++i) checkInstance(i);
            auto checkedInstances = result.instances.size();
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                if (concreteType(id)) validateImplementations(id);
                duplication(id);
                while (checkedInstances < result.instances.size()) checkInstance(checkedInstances++);
                const auto* m = membersOf(id);
                if (!m || result.table[id].parts.empty() || !concreteType(id)) continue;
                for (auto field : m->fields) {
                    if (!fieldBinding(field).initializer) continue;
                    const auto element = result.fieldTypes.find({id, field.file, field.declaration.index, field.declarator});
                    if (element != result.fieldTypes.end()) fieldDefault(field, id, element->second);
                }
                if (!m->destructors.empty()) {
                    const auto ref = m->destructors.front();
                    result.destructorInstances[id] = result.instances.size();
                    FunctionInstance specialized{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, result.table[id].parts, {}, {}};
                    specialized.owner = id;
                    result.instances.push_back(std::move(specialized));
                }
                while (checkedInstances < result.instances.size()) checkInstance(checkedInstances++);
            }
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                const auto* m = membersOf(id);
                if (result.table[id].form == TypeForm::Closure && cCompatible(id)) result.cClosures.insert(id);
                if (m && m->enumeration && !result.table[id].parts.empty() && concreteType(id))
                    for (auto ref : m->blocks) checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
            }
            std::set<Key> checkedGlobals;
            for (const auto& module : index.graph.modules) for (const auto& [name, binding] : module.names) {
                const auto* ref = std::get_if<DeclarationRef>(&binding);
                if (!ref || index.cImports.external(*ref)) continue;
                const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
                if (!vars || vars->declarators[ref->declarator].comptimeParameters || !checkedGlobals.emplace(ref->file, ref->declaration.index, ref->declarator).second) continue;
                const auto value = knownValue(ref->file, vars->declarators[ref->declarator].initializer, declarationType(*ref));
                if (value != deferred) result.globalConstants.emplace(Key{ref->file, ref->declaration.index, ref->declarator}, value);
                else {
                    const auto init = vars->declarators[ref->declarator].initializer;
                    const auto at = ast(ref->file).exprs[init.index].source;
                    if (
                        record(ref->file, init).type != error
                        && !pendingConstant(ref->file, init)
                        && !std::ranges::any_of(
                            result.diagnostics,
                            [&](const auto& d) {
                                return d.severity == DiagnosticSeverity::Error && d.range.file == at.file && at.begin <= d.range.begin && d.range.end <= at.end;
                            }
                        )
                    ) fail(at, "type.global-initializer", "A global initializer must be compile-time known or contain only permitted address constants.");
                }
            }
            checkUninstantiatedConstantUses();
            // An address taken only in discarded arms does not expose the binding.
            // All instances have now recorded which arms they selected.
            for (std::size_t i = 0; i < defaultReads.size(); ++i) {
                const auto [at, binding] = defaultReads[i];
                if (addressExposed(binding)) rejectDefault(at);
            }
            for (const auto& d : guardDiagnostics) {
                if (
                    std::ranges::none_of(
                        result.diagnostics,
                        [&](const auto& other) {
                            return d.range.file == other.range.file
                                && d.range.begin == other.range.begin
                                && d.range.end == other.range.end
                                && d.code == other.code
                                && d.message == other.message;
                        }
                    )
                ) result.diagnostics.push_back(d);
            }
            std::erase_if(result.diagnostics, [&](const Diagnostic& diagnostic) { return result.discarded(diagnostic.range); });
            for (auto& [site, diagnostic] : defaultDiagnostics)
                result.diagnostics.push_back(std::move(diagnostic));
            return std::move(result);
        }

    private:
        using ID = SemanticTypeID;
        using Site = std::pair<FileID, std::size_t>;
        using Key = std::tuple<FileID, std::size_t, std::size_t>;
        static inline constexpr auto deferred = TypeTable::deferred;
        static inline constexpr auto error = TypeTable::error;
        static inline constexpr auto inferred = TypeTable::inferred;

        ProgramTypes result;
        std::map<Site, Site> owners;
        struct ImplementedTrait {
            DeclarationRef trait;
            ID identity;
            DeclarationRef implementation;
            SourceRange at;
            SymbolTable<DeclarationRef> methods{};
            std::vector<DeclarationRef> operators{};
            std::vector<DeclarationRef> defaults{};
            bool forwarded = false;
        };
        struct PendingRequirement {
            const ComptimeParameterList* parameters;
            std::vector<ID> arguments;
            SourceRange at;
            ID trait;
        };
        bool collectingImplementations = true;
        std::vector<PendingRequirement> pendingRequirements;
        std::vector<std::pair<ID, SourceRange>> pendingTypes;
        std::set<ID> rejectedTypes;
        std::map<ID, std::vector<ImplementedTrait>> implementations;
        std::map<Site, NameIndex::TypeMembers> traits;
        std::map<Site, GenericFunction> traitParameters;
        std::set<Site> activeTraitAliases;
        std::map<std::size_t, SourceRange> instanceUses;
        std::map<Site, ID> implementationOwners;
        std::map<Site, std::vector<DeclarationRef>> genericImplementations;
        std::map<Site, std::vector<SourceRange>> implementationBodies;
        std::set<ID> indexedSpecializations;
        std::map<FileID, std::vector<std::pair<SourceRange, DeclarationRef>>> localTraits;
        // Contextual typing uses the concrete type. Bare variants additionally
        // need the type as seen before specializing the enclosing declaration.
        struct Expected {
            ID type, pattern;
            Expected(ID type, ID pattern) : type(type), pattern(pattern) {}
        };

        static inline Expected fixedType(ID type) { return {type, type}; }

        inline Expected bindingType(Expected value, bool mut) {
            const auto qualify = [&](ID id) {
                return mut ? result.table.wrap(TypeForm::Mutable, id) : result.table.valueType(id);
            };
            return {qualify(value.type), qualify(value.pattern)};
        }

        ID returnType = deferred;
        ID returnPattern = deferred;
        bool wrapping = false;
        enum struct ControlKind { Loop, Statement, Value, PayloadlessHandler };
        struct ControlFrame {
            ControlKind kind;
            std::optional<SpelledName> label;
            ControlTarget target;
            Expected expected = fixedType(deferred);
            ID value = deferred;
            bool exits = false;
            std::vector<ExprID> values{};
        };
        std::vector<ControlFrame> controls;
        bool reachable = true;
        std::map<std::pair<FunctionInstance*, Site>, ID> constantsByBinding;
        std::map<Site, std::vector<SourceRange>> exposures;

        struct Guard {
            SourceRange arm, statement;
            const ConditionHead* head;
            bool yes;
        };
        std::map<FileID, std::vector<Guard>> guards;
        std::set<Site> queryingExposure;
        std::vector<Diagnostic> guardDiagnostics;

        inline void indexGuard(FileID file, SourceRange at, const ConditionHead& head, BodySyntax yes, std::optional<BodySyntax> no) {
            guards[file].push_back({bodyRange(file, yes), at, &head, true});
            if (no) guards[file].push_back({bodyRange(file, *no), at, &head, false});
        }

        inline std::optional<bool> exposureGuard(const Guard& guard, FunctionInstance* frame) {
            if (guard.head->type) return {};
            const auto file = guard.arm.file;
            const auto expr = guard.head->condition;
            const auto& syntax = ast(file).exprs[ungroup(file, expr).index].syntax;
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) {
                const auto word = interner.text(literal->spelling);
                if (word == "true" || word == "false") return word == "true";
            }
            if (current != frame || runtimeInput(file, expr) || constantCallers.size() >= maxConstantDepth) return {};
            // Inspect a later guard in its lexical environment. Keep its temporary
            // expression records separate from those of the normal statement walk.
            FunctionInstance evaluation{ast(file).exprs[expr.index].source, {}, {}, {}, {}};
            if (frame) evaluation.owner = frame->owner;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            const auto diagnostics = result.diagnostics.size();
            const auto actual = constantExpression(file, expr, fixedType(deferred));
            const auto known = actual == error ? std::nullopt : knownCondition(file, expr);
            guardDiagnostics.insert(guardDiagnostics.end(), result.diagnostics.begin() + diagnostics, result.diagnostics.end());
            result.diagnostics.resize(diagnostics);
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            return known;
        }

        inline bool addressExposed(Site site) {
            const auto found = exposures.find(site);
            if (found == exposures.end()) return false;
            if (!queryingExposure.insert(site).second) return true;
            const bool exposed = std::ranges::any_of(
                found->second,
                [&](SourceRange at) {
                    auto frame = environment(at).instance;
                    if (!frame && result.discarded(at)) return false;
                    std::optional<std::size_t> runtimeTail;
                    for (const auto& guard : guards[at.file]) {
                        if (at.begin < guard.arm.begin || at.end > guard.arm.end) continue;
                        if (frame) {
                            const auto it = frame->checkedBranches.find({guard.arm.begin, guard.arm.end});
                            if (it != frame->checkedBranches.end() && !it->second) return false;
                        }
                        const auto known = runtimeTail == guard.statement.begin ? std::nullopt : exposureGuard(guard, frame);
                        if (known && *known != guard.yes) return false;
                        runtimeTail = !known && !guard.yes ? std::optional{guard.arm.begin} : std::nullopt;
                    }
                    return true;
                }
            );
            queryingExposure.erase(site);
            return exposed;
        }
        std::set<Site> mutableVoidWarnings;
        std::optional<SourceRange> pathBase;
        std::set<Site> pathWarnings;
        std::map<FileID, std::vector<std::optional<bool>>> literalSubtrees;
        std::map<FileID, std::vector<const NameUse*>> parameterUses;
        struct Scope {
            std::map<Site, ID> bindings;
            std::map<Site, ID> syntaxTypes;
            std::map<Key, ID> declared;
            std::set<Key> active;
            std::set<Key> initialized;
            std::map<Site, ID> bindingPatterns, expressionPatterns, applicationPatterns;
        };
        Scope global, local;
        FunctionInstance* current = nullptr;
        std::size_t currentID = 0;
        std::map<Site, GenericFunction> generics, typeParameters;
        std::set<Site> visitedParameterLists;
        std::map<ID, SourceRange> instantiationSites;
        std::set<ID> evaluatingDup;
        std::set<Site> circularDup;
        std::map<std::pair<Site, std::vector<ID>>, std::size_t> instanceIDs;

        struct EvaluationScope {
            FunctionInstance* instance;
            std::size_t id;
            Scope* bindings;
        };
        static constexpr std::size_t maxConstantDepth = 16;
        std::vector<EvaluationScope> constantCallers;
        std::map<Site, DeclarationRef> parametricBindings;
        using ConstantKey = std::tuple<Site, std::optional<std::size_t>, std::vector<ID>>;
        struct ConstantInstance {
            std::optional<ID> value;
            std::size_t index = 0;
        };
        std::map<ConstantKey, ConstantInstance> constantInstances;
        std::optional<SourceRange> constantUse;
        std::optional<std::size_t> constantSlot;

        inline EvaluationScope environment(SourceRange at, std::optional<DeclID> exclude = {}) {
            const auto contains = [&](FunctionInstance* f) {
                return f && f->contains(at) && (!exclude || f->declaration != *exclude);
            };
            if (contains(current)) return {current, currentID, &local};
            for (auto it = constantCallers.rbegin(); it != constantCallers.rend(); ++it)
                if (contains(it->instance)) return *it;
            return {nullptr, 0, &global};
        }
        inline Scope& scope(SourceRange at) { return *environment(at).bindings; }
        inline TypedExpression& record(FileID file, ExprID id) {
            return result.expression(ast(file).exprs[id.index].source, id, current);
        }

        inline const NameUse* placeBinding(FileID file, ExprID id) const {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* m = std::get_if<MemberExpr>(&node); m && !m->dereference) return placeBinding(file, m->operand);
            if (const auto* i = std::get_if<IndexExpr>(&node)) return placeBinding(file, i->operand);
            if (const auto* p = std::get_if<PostfixExpr>(&node); p && interner.text(p->operation) == "!") return placeBinding(file, p->operand);
            return use(file, id);
        }

        inline ID convertConstant(ID original, ID want) {
            if (original == deferred) return deferred;
            const auto& value = result.table[original];
            const auto from = value.parts.front();
            if (from == want) return original;
            if (value.bits) return result.table.valueArgument(want, result.table.convertBits(*value.bits, from, want));
            auto converted = value;
            converted.parts.front() = want;
            return result.table.intern(std::move(converted));
        }

        inline ID knownValue(FileID file, ExprID id, ID want) {
            const auto& checked = record(file, id);
            if (checked.type.index <= inferred.index) return deferred;
            want = result.table.valueType(want);
            if (want.index <= inferred.index || result.table.inferredArray(want)) want = checked.type;
            if (checked.constantBits) return result.table.valueArgument(want, result.table.convertBits(*checked.constantBits, checked.type, want));
            return convertConstant(checked.constantValue.value_or(deferred), want);
        }

        inline bool needsRelocation(ID value) const {
            const auto& v = result.table[value];
            if (v.address || result.table[v.parts.front()].form == TypeForm::Slice) return true;
            return std::ranges::any_of(v.elements.runs, [&](const auto& run) { return needsRelocation(run.second); });
        }

        inline void setConstant(FileID file, ExprID id, ID value) {
            if (value == deferred) return;
            auto& checked = record(file, id);
            checked.constantValue = value;
            checked.constantBits = result.table[value].bits;
        }

        inline std::optional<StaticAddress> staticPlace(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* mark = std::get_if<PostfixExpr>(&syntax); mark && interner.text(mark->operation) == "!")
                return staticPlace(file, mark->operand);
            if (const auto* member = std::get_if<MemberExpr>(&syntax); member && !member->dereference) {
                const auto* fields = membersOf(record(file, member->operand).type);
                const auto& selected = record(file, id).target;
                if (!fields || fields->enumeration || !selected) return {};
                const auto it = std::ranges::find_if(fields->fields, [&](const auto& f) { return f == *selected; });
                if (it == fields->fields.end()) return {};
                auto base = staticPlace(file, member->operand);
                if (base) base->path.push_back(it - fields->fields.begin());
                return base;
            }
            if (const auto* item = std::get_if<IndexExpr>(&syntax); item && !item->slice) {
                const auto& container = result.table[record(file, item->operand).type];
                const auto position = record(file, item->index).constantBits;
                if (container.form != TypeForm::Array || !container.length || !position || *position >= *container.length) return {};
                auto base = staticPlace(file, item->operand);
                if (base) base->path.push_back(*position);
                return base;
            }
            const auto* ref = identity(use(file, id));
            if (!ref || !std::holds_alternative<VariableDecl>(ast(ref->file).decls[ref->declaration.index].syntax)) return {};
            return StaticAddress{{ref->file, ref->declaration.index, ref->declarator}, result.table.valueType(declarationType(*ref))};
        }

        inline bool valueParameterType(ID id, std::set<ID>& visiting) {
            const auto& shape = result.table[result.table.valueType(id)];
            if (shape.form == TypeForm::Primitive) return TypeTable::width(shape.name) || shape.name == "bool" || shape.name == "void";
            if (shape.form == TypeForm::Pointer) return result.table.pointedTrait(id) == deferred;
            if (shape.form == TypeForm::Closure) return shape.captures.empty();
            if (shape.form == TypeForm::Nullable || shape.form == TypeForm::Array || shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange)
                return valueParameterType(shape.parts.front(), visiting);
            const auto* m = membersOf(id);
            if (!m || !m->completeBody || !m->destructors.empty()) return false;
            for (auto parent : visiting)
                if (result.table[parent].declaration == shape.declaration && !hasTypeArgument(parent, id)) return false;
            if (!visiting.insert(id).second) return false;
            bool valid = !m->enumeration || result.table[enumTag(*m)].name != "void";
            for (auto ref : m->fields) valid &= valueParameterType(specializeType(id, declarationType(ref)), visiting);
            if (m->enumeration) for (const auto& [name, target] : m->names) {
                const auto* ref = identityOf(target);
                if (ref && target.kind == "variant" && variantItem(*ref).payload)
                    valid &= valueParameterType(specializeType(id, type(ref->file, *variantItem(*ref).payload)), visiting);
            }
            visiting.erase(id);
            return valid;
        }

        inline bool valueParameterType(ID id) {
            std::set<ID> visiting;
            return result.table[id].name != "void" && valueParameterType(id, visiting);
        }

        inline void collectParameters(Site owner, const ComptimeParameterList& list, std::map<Site, GenericFunction>& into) {
            if (!visitedParameterLists.insert(owner).second) return;
            auto generic = parameterPattern(owner, list);
            if (!generic) return;
            into.emplace(owner, std::move(*generic));
        }

        // Only a parameter declared with the meta-trait names a constraint.
        // Both 'type' and 'enum' instead supply a type for later values.
        std::set<ID> traitKindParameters;

        inline std::optional<GenericFunction> parameterPattern(Site owner, const ComptimeParameterList& list) {
            GenericFunction generic;
            // Each constraint sees all parameters declared before it.
            const auto append = [&](const SpelledName& name, SemanticType shape) {
                const auto id = result.table.intern(std::move(shape));
                generic.parameters.push_back(id);
                global.bindings.emplace(Site{name.at.source.file, name.at.source.begin}, id);
            };
            for (const auto& param : list.items) {
                if (!param.name || param.pack) return {};
                SemanticType shape{TypeForm::Parameter, std::string(interner.text(param.name->symbol)), {}, {}, owner};
                if (param.constraint) {
                    const auto t = type(owner.first, *param.constraint);
                    if (t.index <= inferred.index) return {};
                    const auto& kind = result.table[t];
                    if (kind.form == TypeForm::Trait || kind.form == TypeForm::TraitCombination || traitKindParameters.contains(t)) {
                        append(*param.name, std::move(shape));
                        continue;
                    }
                    if (kind.form == TypeForm::Slice || kind.form == TypeForm::Function || kind.form == TypeForm::Iterator) {
                        fail(param.at.source, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
                        return {};
                    }
                    if (concreteType(t) && !valueParameterType(t)) {
                        if (
                            kind.form == TypeForm::Nominal
                            || kind.form == TypeForm::Array
                            || kind.form == TypeForm::Closure
                            || kind.form == TypeForm::Nullable
                            || kind.form == TypeForm::Primitive
                        )
                            fail(param.at.source, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
                        return {};
                    }
                    shape.form = TypeForm::ValueParameter;
                    shape.parts.push_back(t);
                }
                else if (!param.category) return {};
                append(*param.name, std::move(shape));
                if (param.category && interner.text(*param.category) == "trait") traitKindParameters.insert(generic.parameters.back());
            }
            return generic;
        }

        inline const std::map<Site, ID>& lexicalBindings(const NameUse& use) {
            const auto at = *use.target.binding;
            if (current && current->contains(use.range) && local.bindings.contains({at.file, at.begin})) return local.bindings;
            const auto& bindings = scope(at).bindings;
            if (use.target.kind == "comptime-parameter" && !bindings.contains({at.file, at.begin})) return global.bindings;
            return bindings;
        }

        inline ID specializeMember(ID value, std::optional<ID> owner, std::optional<ID> trait) {
            if (owner) value = specializeType(*owner, value);
            if (trait && !result.table[*trait].parts.empty())
                value = substitute(traitParameters.at(*result.table[*trait].declaration), value, result.table[*trait].parts);
            return value;
        }

        inline ID specializeBinding(ID value, SourceRange at) {
            if (!current || !current->contains(at)) return value;
            return specializeMember(value, current->owner, current->trait);
        }

        inline ID valueBinding(const NameUse* use) {
            if (!use || use->target.kind != "comptime-parameter" || !use->target.binding) return deferred;
            const auto at = *use->target.binding;
            const auto& bindings = lexicalBindings(*use);
            auto it = bindings.find({at.file, at.begin});
            if (it == bindings.end()) return deferred;
            const auto value = specializeBinding(it->second, use->range);
            const auto form = result.table[value].form;
            return form == TypeForm::ValueParameter || form == TypeForm::ValueArgument ? value : deferred;
        }

        bool needConstant = false;

        inline ID constantExpression(FileID file, ExprID expr, Expected expected, bool exact = false) {
            const auto saved = std::exchange(needConstant, true);
            const auto actual = expression(file, expr, expected, exact);
            needConstant = saved;
            return actual;
        }

        inline ID comptimeArgument(
            FileID file,
            TypeOrExpr operand,
            const GenericFunction& generic,
            const std::vector<ID>& arguments,
            std::size_t slot,
            std::optional<ID> owner,
            std::optional<ID> trait
        ) {
            const auto& pattern = result.table[generic.parameters[slot]];
            if (pattern.form != TypeForm::ValueParameter) return typeArgument(file, operand);
            const auto want = specializeMember(substitute(generic, pattern.parts.front(), arguments), owner, trait);
            const auto* expr = std::get_if<ExprID>(&operand);
            const auto at = expr ? ast(file).exprs[expr->index].source : ast(file).types[std::get<TypeID>(operand).index].source;
            if (want != pattern.parts.front() && concreteType(want) && !valueParameterType(want))
                return fail(at, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
            if (want == error || want == deferred) return want;
            if (!expr) return fail(at, "type.comptime-value", "Supply a compile-time value here.");
            const auto actual = constantExpression(file, *expr, {want, pattern.parts.front()}, true);
            if (actual == error) return error;
            if (const auto value = knownValue(file, *expr, want); value != deferred) return value;
            const auto binding = valueBinding(use(file, ungroup(file, *expr)));
            if (binding != deferred && result.table[binding].parts.front() == want) return binding;
            if (validatingDefault() && pendingConstant(file, *expr)) return deferred;
            return fail(ast(file).exprs[expr->index].source, "type.comptime-value", "The argument must be known at compile time.");
        }

        std::set<Site> evaluatingDefaults;

        inline ID defaultArgument(const ComptimeParameterList& list, const GenericFunction& generic, const std::vector<ID>& arguments, std::size_t slot, std::optional<ID> owner = {}, std::optional<ID> trait = {}) {
            const auto& parameter = list.items[slot];
            if (parameter.defaults.empty()) return deferred;
            const auto at = parameter.at.source;
            if (!evaluatingDefaults.emplace(at.file, at.begin).second)
                return fail(at, "type.declaration-cycle", "This compile-time argument depends on its own default.");
            FunctionInstance evaluation{parameter.at.source, {}, {}, {}, {}};
            evaluation.owner = owner;
            evaluation.trait = trait;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            for (std::size_t i = 0; i < slot; ++i) {
                const auto name = list.items[i].name->at.source;
                local.bindings.emplace(Site{name.file, name.begin}, arguments[i]);
            }
            const auto value = comptimeArgument(at.file, parameter.defaults.front(), generic, arguments, slot, owner, trait);
            local = std::move(callerScope);
            current = caller;
            constantCallers.pop_back();
            evaluatingDefaults.erase({at.file, at.begin});
            return value;
        }

        inline void collectGeneric(FileID file, DeclID id) {
            const auto& syntax = ast(file).decls[id.index].syntax;
            if (const auto* exported = std::get_if<ExportDecl>(&syntax)) {
                collectGeneric(file, exported->declaration);
                return;
            }
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            if (!fn || !fn->name || !fn->comptimeParameters) return;
            collectParameters({file, id.index}, *fn->comptimeParameters, generics);
        }

        inline void checkInstance(std::size_t instanceID) {
            if (result.forwarding.contains(instanceID)) return;
            auto& instance = result.instances[instanceID];
            const auto& declaration = ast(instance.source.file).decls[instance.declaration.index].syntax;
            if (std::holds_alternative<VariableDecl>(declaration) || std::holds_alternative<FieldDecl>(declaration)) return;
            current = &instance;
            currentID = instanceID;
            const auto file = instance.source.file;
            if (instance.defaultMethod) {
                const std::vector<ID> arguments(instance.arguments.begin() + 2, instance.arguments.end());
                defaultBody({file, instance.declaration}, arguments);
                specializeDefault(instance);
                current = nullptr;
                local = {};
                return;
            }
            if (instance.owner) {
                const auto& syntax = ast(file).decls[instance.declaration.index].syntax;
                if (std::holds_alternative<FunctionDecl>(syntax) || std::holds_alternative<OperatorDecl>(syntax)) {
                    const auto& params = methodParameters({file, instance.declaration});
                    if (params) {
                        const auto offset = instance.arguments.size() - params->items.size();
                        for (std::size_t i = 0; i < params->items.size(); ++i) bind(params->items[i].name, fixedType(instance.arguments[offset + i]));
                    }
                }
                if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                    functionBody(file, *fn, instance.signature);
                }
                else if (const auto* op = std::get_if<OperatorDecl>(&syntax)) {
                    const auto& parts = result.table[instance.signature].parts;
                    if (!parts.empty()) {
                        if (op->operation.spelling && interner.text(*op->operation.spelling) == "if" && parts.front() != result.table.primitive("bool"))
                            fail(op->operation.at.source, "type.condition-result", "op if must return bool.");
                        if (op->comptimeParameters) validateIndex({file, instance.declaration}, *instance.owner, instance.signature);
                        if (op->body) callableBody(file, *op, parts);
                    }
                }
                else {
                    const auto& d = std::get<DestructorDecl>(syntax);
                    bind(d.receiver, bindingType({*instance.owner, ownerPattern(*instance.owner)}, d.mutableReceiver));
                    const auto saved = std::exchange(returnType, result.table.primitive("void"));
                    statement(file, d.body, returnType);
                    returnType = saved;
                }
                current = nullptr;
                local = {};
                return;
            }
            const auto& fn = std::get<FunctionDecl>(ast(file).decls[instance.declaration.index].syntax);
            for (std::size_t i = 0; i < instance.arguments.size(); ++i)
                bind(fn.comptimeParameters->items[i].name, fixedType(instance.arguments[i]));
            const auto firstDiagnostic = result.diagnostics.size();
            functionBody(file, fn, instance.signature);
            if (result.diagnostics.size() > firstDiagnostic) {
                std::string specialization(interner.text(fn.name->symbol));
                specialization += "<";
                for (std::size_t i = 0; i < instance.arguments.size(); ++i) {
                    if (i) specialization += ", ";
                    specialization += result.table.spelling(instance.arguments[i]);
                }
                for (auto i = firstDiagnostic; i < result.diagnostics.size(); ++i)
                    if (instance.contains(result.diagnostics[i].range)) result.diagnostics[i].message += " In " + specialization + ">.";
                const auto site = instanceUses.find(instanceID);
                if (
                    site != instanceUses.end()
                    && std::any_of(
                        result.diagnostics.begin() + firstDiagnostic,
                        result.diagnostics.end(),
                        [&](const Diagnostic& d) { return d.code == "type.binary-operator" && instance.contains(d.range); }
                    )
                )
                    fail(site->second, "type.instantiation", "An operator required by " + specialization + "> is unavailable.");
            }
            current = nullptr;
            local = {};
        }

        inline const AST& ast(FileID file) const { return index.files.at(file)->ast; }
        inline ID fail(SourceRange at, std::string code, std::string message) {
            if (!index.files.at(at.file)->hasError(at)) {
                if (
                    current
                    && current->trait
                    && std::ranges::any_of(
                        result.diagnostics,
                        [&](const Diagnostic& d) {
                            return d.range.file == at.file && d.range.begin == at.begin && d.range.end == at.end && d.code == code && d.message == message;
                        }
                    )
                ) return error;
                result.diagnostics.push_back({std::move(code), std::move(message), at});
            }
            return error;
        }
        inline void bind(const std::optional<SpelledName>& name, Expected value) {
            if (!name) return;
            const auto at = name->at.source;
            const Site site{at.file, at.begin};
            auto& state = scope(at);
            if (state.bindings.emplace(site, value.type).second) {
                if (value.pattern != value.type) state.bindingPatterns.emplace(site, value.pattern);
                auto& declarations = current && current->contains(at) ? current->declarations : result.files.at(at.file).declarations;
                declarations.push_back({name->symbol, at, value.type});
            }
        }

        template<typename NodeID>
        inline const NameUse* use(FileID file, NodeID id) const {
            const auto& resolved = names.at(file);
            const auto& entries = [&]() -> const auto& {
                if constexpr (std::is_same_v<NodeID, TypeID>) return resolved.types;
                else return resolved.expressions;
            }();
            const auto& items = entries[id.index];
            if (constantSlot && items.size() > 1)
                for (auto i : items) if (resolved.uses[i].declarator == constantSlot) return &resolved.uses[i];
            return items.empty() ? nullptr : &resolved.uses[items.back()];
        }

        static inline const DeclarationRef* identityOf(const NameTarget& target) {
            return target.identity ? std::get_if<DeclarationRef>(&*target.identity) : nullptr;
        }

        inline const DeclarationRef* identity(const NameUse* entry) const {
            if (!entry || !entry->target.identity) return nullptr;
            return std::get_if<DeclarationRef>(&*entry->target.identity);
        }

        inline ID nominal(DeclarationRef ref, const SpelledName& name) {
            if (
                auto record = index.cImports.recordIdentity.find({ref.file, ref.declaration.index});
                record != index.cImports.recordIdentity.end()
                && record->second != ref
            ) return declarationType(record->second);
            const auto module = index.graph.files.at(ref.file).module;
            const auto& blocks = index.graph.modules[module.index].blocks;
            if (const auto it = blocks.find(name.symbol); it != blocks.end()) ref = it->second.front();
            std::string spelling(interner.text(name.symbol));
            auto ancestor = module;
            while (index.graph.modules[ancestor.index].parent) {
                const auto& part = index.graph.modules[ancestor.index];
                spelling = std::string(interner.text(*part.name)) + ":" + spelling;
                ancestor = *part.parent;
            }
            return result.table.intern({TypeForm::Nominal, std::move(spelling), {}, {}, Site{ref.file, ref.declaration.index}});
        }

        inline ID signature(FileID file, TypeID returns, const Parameters& params, TypeForm form, ID receiverType = deferred) {
            if (receiverType != deferred) for (const auto& p : params.items)
                    if (p.receiver) bind(p.name, bindingType({receiverType, ownerPattern(receiverType)}, p.mutableReceiver));
            SemanticType shape{form, {}, {type(file, returns)}};
            if (valueTypeAt(shape.parts.front(), ast(file).types[returns.index].source) == error) return error;
            if (result.table.inferredArray(shape.parts.front())) return fail(ast(file).types[returns.index].source, "type.array-length", "A return type needs a fixed array length.");
            for (const auto& param : params.items) {
                if (param.pack || (!param.type && !param.receiver)) return deferred;
                const auto parameter = param.receiver ? receiverType : type(file, *param.type);
                if (param.receiver && parameter == deferred) return deferred;
                if (result.table.inferredArray(parameter)) return fail(param.at.source, "type.array-length", "A runtime parameter needs a fixed array length.");
                if (!param.receiver && valueTypeAt(parameter, param.at.source) == error) return error;
                shape.parts.push_back(param.transfer ? result.table.valueType(parameter) : param.mutableReceiver ? result.table.wrap(TypeForm::Mutable, parameter) : parameter);
                shape.transfers.push_back(param.transfer);
            }
            return callableType(std::move(shape));
        }

        inline ID callableType(SemanticType shape) {
            for (auto part : shape.parts)
                if (part == deferred || part == inferred || part == error) return part == error ? error : deferred;
            return result.table.intern(std::move(shape));
        }

        inline ID ownerType(FileID file, DeclID id) {
            if (const auto impl = implementationOwners.find({file, id.index}); impl != implementationOwners.end()) return impl->second;
            const auto it = owners.find({file, id.index});
            return it == owners.end() ? deferred : declarationType({it->second.first, DeclID{it->second.second}});
        }

        inline ID substitute(const GenericFunction& generic, ID pattern, const std::vector<ID>& arguments) {
            auto& table = result.table;
            const auto& parameters = generic.parameters;
            const auto found = std::ranges::find(parameters, pattern);
            if (found != parameters.end()) return arguments[found - parameters.begin()];
            const auto& original = table[pattern];
            // The identity of self is bound as a whole. Unknown arguments of
            // its trait do not make the receiver itself an unknown value.
            if (original.form == TypeForm::TraitSelf || (original.parts.empty() && original.captures.empty())) return pattern;
            auto shape = original;
            if (shape.lengthParameter) {
                const auto bound = substitute(generic, *shape.lengthParameter, arguments);
                if (bound == TypeTable::deferred || bound == TypeTable::error) return bound;
                if (table[bound].bits) {
                    shape.length = table[bound].bits;
                    shape.lengthParameter.reset();
                }
                else shape.lengthParameter = bound;
            }
            if (shape.lengthExpression) {
                bool concrete = true;
                for (auto& [site, argument] : shape.lengthExpression->bindings) {
                    argument = substitute(generic, argument, arguments);
                    if (argument.index <= inferred.index) return argument;
                    concrete &= concreteType(argument);
                }
                if (concrete) {
                    const auto bound = evaluateArrayLength(*shape.lengthExpression);
                    if (bound.index <= inferred.index) return bound;
                    shape.length = table[bound].bits;
                    shape.lengthExpression.reset();
                }
            }
            for (auto& part : shape.parts) {
                part = substitute(generic, part, arguments);
                if (part == TypeTable::deferred || part == TypeTable::error) return part;
            }
            for (auto& capture : shape.captures) {
                capture = substitute(generic, capture, arguments);
                if (capture == TypeTable::deferred || capture == TypeTable::error) return capture;
            }
            return shape == original ? pattern : table.intern(std::move(shape));
        }

        inline ID specializeType(ID owner, ID pattern) {
            const auto& shape = result.table[owner];
            if (shape.parts.empty() || !shape.declaration || !typeParameters.contains(*shape.declaration)) return pattern;
            return substitute(typeParameters.at(*shape.declaration), pattern, shape.parts);
        }

        // Keep patterns local to the current instantiation. They are only used
        // to resolve names, never as the types of checked expressions or MIR.
        inline ID ownerPattern(ID owner) {
            owner = result.table.valueType(owner);
            const auto& shape = result.table[owner];
            if (!shape.declaration || shape.parts.empty()) return owner;
            const auto params = typeParameters.find(*shape.declaration);
            if (params == typeParameters.end()) return owner;
            auto pattern = shape;
            pattern.parts = params->second.parameters;
            return result.table.intern(std::move(pattern));
        }

        inline ID bindingPattern(const NameUse* entry, ID actual) {
            if (!entry || !entry->target.binding) return actual;
            const auto at = *entry->target.binding;
            const Site site{at.file, at.begin};
            if (entry->target.kind == "comptime-parameter") {
                const auto it = global.bindings.find(site);
                return it == global.bindings.end() ? inferred : it->second;
            }
            const auto& patterns = scope(at).bindingPatterns;
            const auto it = patterns.find(site);
            return it == patterns.end() ? actual : it->second;
        }

        inline Expected memberTypes(Expected owner, ID declared) {
            return {specializeType(owner.type, declared), specializeType(owner.pattern, declared)};
        }

        inline ID elementPattern(ID pattern) const {
            const auto& parts = result.table[result.table.valueType(pattern)].parts;
            return parts.empty() ? deferred : result.table.valueType(parts.front());
        }

        inline ID callablePattern(FileID file, TypeID output, const Parameters& parameters, ID actual) {
            auto shape = result.table[actual];
            if (shape.parts.size() != parameters.items.size() + 1) return deferred;
            shape.parts.front() = writtenPattern(file, output, shape.parts.front());
            for (std::size_t i = 0; i < parameters.items.size(); ++i) {
                const auto& p = parameters.items[i];
                if (p.type) shape.parts[i + 1] = writtenPattern(file, *p.type, shape.parts[i + 1]);
            }
            return result.table.intern(std::move(shape));
        }

        inline ID writtenPattern(FileID file, TypeOrExpr operand, ID actual) {
            if (!current || actual.index <= inferred.index) return actual;
            const NameUse* entry = nullptr;
            const ComptimeArgumentList* args = nullptr;
            std::optional<TypeOrExpr> element;
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                const auto& node = ast(file).types[id->index];
                if (const auto it = global.syntaxTypes.find({file, id->index}); it != global.syntaxTypes.end() && it->second.index > inferred.index)
                    return it->second;
                if (const auto* group = std::get_if<GroupType>(&node.syntax)) return writtenPattern(file, group->type, actual);
                if (const auto* fn = std::get_if<FunctionType>(&node.syntax)) return callablePattern(file, fn->result, fn->parameters, actual);
                if (const auto* fn = std::get_if<ClosureType>(&node.syntax)) {
                    auto shape = result.table[callablePattern(file, fn->result, fn->parameters, actual)];
                    for (std::size_t i = 0; i < fn->captures.size() && i < shape.captures.size(); ++i)
                        shape.captures[i] = writtenPattern(file, fn->captures[i], shape.captures[i]);
                    return result.table.intern(std::move(shape));
                }
                if (const auto* iter = std::get_if<IteratorType>(&node.syntax); iter && result.table[actual].parts.size() == 2) {
                    auto shape = result.table[actual];
                    shape.parts.front() = writtenPattern(file, iter->yielded, shape.parts.front());
                    shape.parts.back() = writtenPattern(file, iter->returned, shape.parts.back());
                    return result.table.intern(std::move(shape));
                }
                if (const auto* range = std::get_if<RangeType>(&node.syntax)) element = range->first;
                if (const auto* q = std::get_if<QualifierType>(&node.syntax)) {
                    // A transfer parameter's binding mutability isn't part of its signature.
                    if (interner.text(q->qualifier) == "!" && result.table[actual].form != TypeForm::Mutable) return writtenPattern(file, q->type, actual);
                    element = q->type;
                }
                if (const auto* a = std::get_if<ArrayType>(&node.syntax)) element = a->element;
                if (const auto* s = std::get_if<SliceType>(&node.syntax)) element = s->element;
                if (const auto* n = std::get_if<NamedType>(&node.syntax); n && n->arguments) args = &*n->arguments;
                if (const auto* p = std::get_if<PathType>(&node.syntax); p && p->segment.arguments) args = &*p->segment.arguments;
                if (const auto* of = std::get_if<TypeOf>(&node.syntax)) return expressionPattern(file, of->expression);
                entry = use(file, *id);
            }
            else {
                const auto expr = ungroup(file, std::get<ExprID>(operand));
                const auto& syntax = ast(file).exprs[expr.index].syntax;
                if (const auto* wrap = std::get_if<TypeOperandExpr>(&syntax)) return writtenPattern(file, wrap->type, actual);
                if (const auto* q = std::get_if<PostfixExpr>(&syntax)) {
                    if (interner.text(q->operation) == "!" && result.table[actual].form != TypeForm::Mutable) return writtenPattern(file, q->operand, actual);
                    element = q->operand;
                }
                if (const auto* a = std::get_if<IndexExpr>(&syntax)) element = a->operand;
                if (const auto* fn = std::get_if<CallExpr>(&syntax); fn && result.table[actual].form == TypeForm::Function) {
                    auto shape = result.table[actual];
                    if (shape.parts.size() != fn->arguments.items.size() + 1) return deferred;
                    shape.parts.front() = writtenPattern(file, fn->callee, shape.parts.front());
                    for (std::size_t i = 0; i < fn->arguments.items.size(); ++i) {
                        const auto& arg = fn->arguments.items[i];
                        if (!arg.value) continue;
                        auto value = *arg.value;
                        if (const auto* pre = std::get_if<PrefixExpr>(&ast(file).exprs[value.index].syntax); pre && interner.text(pre->operation) == "~")
                            value = pre->operand;
                        shape.parts[i + 1] = writtenPattern(file, value, shape.parts[i + 1]);
                    }
                    return result.table.intern(std::move(shape));
                }
                args = typeArguments(file, expr);
                entry = use(file, expr);
            }
            if (element && !result.table[actual].parts.empty()) {
                auto shape = result.table[actual];
                shape.parts.front() = writtenPattern(file, *element, shape.parts.front());
                return result.table.intern(std::move(shape));
            }
            if (args) {
                const auto found = local.applicationPatterns.find({file, args->at.source.begin});
                if (found != local.applicationPatterns.end()) return found->second;
            }
            return bindingPattern(entry, actual);
        }

        inline ID expressionPattern(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& checked = record(file, id);
            const auto actual = checked.type;
            if (!current || actual.index <= inferred.index) return actual;
            if (const auto it = local.expressionPatterns.find({file, id.index}); it != local.expressionPatterns.end()) return it->second;
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* member = std::get_if<MemberExpr>(&syntax); member && checked.target && checked.receiver.empty()) {
                auto owner = expressionPattern(file, checked.traitReceiver.value_or(member->operand));
                if (member->dereference) owner = elementPattern(owner);
                if (const auto* field = std::get_if<FieldDecl>(&syntaxOf(*checked.target)))
                    return specializeType(owner, type(checked.target->file, field->type));
                if (std::holds_alternative<EnumDecl>(syntaxOf(*checked.target))) {
                    const auto& payload = variantItem(*checked.target).payload;
                    if (payload) return specializeType(owner, type(checked.target->file, *payload));
                }
            }
            if (checked.target) {
                const auto ref = *checked.target;
                if (const auto* op = std::get_if<OperatorDecl>(&syntaxOf(ref)); op && op->result && !op->comptimeParameters) {
                    if (const auto* path = std::get_if<PathExpr>(&syntax); path && checked.pathOwner) {
                        const auto owner = *checked.pathOwner;
                        const auto pattern = writtenPattern(file, path->base, owner);
                        if (pattern != owner)
                            return specializeType(pattern, memberSignature(ref, *op->result, op->parameters, owner));
                    }
                    if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                        const auto receiver = op->parameters.items.front().receiver ? binary->left : binary->right;
                        return specializeType(expressionPattern(file, receiver), type(ref.file, *op->result));
                    }
                    if (const auto* prefix = std::get_if<PrefixExpr>(&syntax))
                        return specializeType(expressionPattern(file, prefix->operand), type(ref.file, *op->result));
                }
            }
            if (const auto* index = std::get_if<IndexExpr>(&syntax)) {
                auto owner = expressionPattern(file, index->operand);
                if (checked.target && std::holds_alternative<OperatorDecl>(syntaxOf(*checked.target))) {
                    const auto& value = operatorDecl(*checked.target).result;
                    if (value) owner = specializeType(owner, type(checked.target->file, *value));
                }
                const auto form = result.table[record(file, index->index).type].form;
                if (index->slice || checked.rangeType != deferred || form == TypeForm::Range || form == TypeForm::InclusiveRange) {
                    const auto& slice = result.table[actual];
                    if (slice.form != TypeForm::Slice) return owner;
                    auto element = elementPattern(owner);
                    if (result.table[slice.parts.front()].form == TypeForm::Mutable) element = result.table.wrap(TypeForm::Mutable, element);
                    return result.table.wrap(TypeForm::Slice, element);
                }
                return elementPattern(owner);
            }
            if (const auto* post = std::get_if<PostfixExpr>(&syntax)) {
                const auto operand = expressionPattern(file, post->operand);
                return interner.text(post->operation) == "??" ? elementPattern(operand) : operand;
            }
            if (const auto* pre = std::get_if<PrefixExpr>(&syntax)) {
                const auto op = interner.text(pre->operation);
                if (op == "*") return elementPattern(expressionPattern(file, pre->operand));
                if (op == "&" && result.table[actual].form == TypeForm::Pointer) {
                    auto element = expressionPattern(file, pre->operand);
                    if (result.table[result.table[actual].parts.front()].form == TypeForm::Mutable) element = result.table.wrap(TypeForm::Mutable, element);
                    return result.table.wrap(TypeForm::Pointer, element);
                }
                if (op == "~" || op == "dup") return expressionPattern(file, pre->operand);
            }
            if (const auto* ctor = std::get_if<ConstructionExpr>(&syntax)) return writtenPattern(file, ctor->constructor, actual);
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return writtenPattern(file, cast->target, actual);
            return result.table.valueType(bindingPattern(use(file, id), actual));
        }

        inline ID receiverPattern(FileID file, ExprID callee, ID owner) {
            if (!current) return owner;
            const auto& syntax = ast(file).exprs[callee.index].syntax;
            if (const auto* path = std::get_if<PathExpr>(&syntax)) return writtenPattern(file, path->base, owner);
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                const auto base = expressionPattern(file, member->operand);
                return member->dereference ? elementPattern(base) : base;
            }
            return owner;
        }

        inline ID memberSignature(DeclarationRef ref, TypeID output, const Parameters& parameters, ID owner) {
            auto* caller = std::exchange(current, nullptr);
            const auto sig = signature(ref.file, output, parameters, TypeForm::Closure, ownerPattern(owner));
            current = caller;
            return sig;
        }

        inline ID instantiateMethod(FileID file, ExprID id, SourceRange at, DeclarationRef ref, const FunctionDecl& fn, ID owner) {
            const auto sig = memberSignature(ref, fn.result, fn.parameters, owner);
            const auto method = specializeType(owner, sig);
            if (method.index <= inferred.index || validatingDefault()) return method;
            const auto pattern = receiverPattern(file, id, owner);
            if (pattern != owner) local.expressionPatterns[{file, id.index}] = specializeType(pattern, sig);
            auto& checked = record(file, id);
            // Call-site types retain the abstract self, but the method body
            // belongs to the actual instantiation of the containing type.
            const auto concrete = runtimeType(owner);
            checked.instance = functionInstance(at, ref, result.table[concrete].parts, runtimeType(method), concrete);
            return checked.instance ? method : error;
        }

        using ConditionKey = std::tuple<FileID, std::size_t, std::optional<ID>, std::vector<ID>>;
        std::map<ConditionKey, std::optional<bool>> evaluatedConditions;
        std::set<std::tuple<FileID, std::size_t, FileID, std::size_t>> conditionErrors;

        inline std::optional<bool> evaluateCondition(
            DeclarationRef ref,
            ExprID expr,
            std::optional<ID> owner,
            const std::optional<ComptimeParameterList>& params,
            const std::vector<ID>& args
        ) {
            const ConditionKey key{ref.file, ref.declaration.index, owner, args};
            const auto [entry, fresh] = evaluatedConditions.emplace(key, std::nullopt);
            if (!fresh) return entry->second;
            if (constantCallers.size() >= maxConstantDepth) {
                fail(ast(ref.file).exprs[expr.index].source, "type.constant-depth", "Too many nested declaration conditions.");
                return {};
            }
            const auto& node = ast(ref.file).decls[ref.declaration.index];
            FunctionInstance evaluation{node.source, ref.declaration, args, {}, {}};
            evaluation.owner = owner;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            if (params && args.size() >= params->items.size()) {
                const auto offset = args.size() - params->items.size();
                for (std::size_t i = 0; i < params->items.size(); ++i) bind(params->items[i].name, fixedType(args[offset + i]));
            }
            const auto actual = constantExpression(ref.file, expr, fixedType(deferred));
            condition(ref.file, expr, actual);
            entry->second = knownCondition(ref.file, expr);
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            return entry->second;
        }

        inline bool permits(
            DeclarationRef ref,
            const std::optional<DeclarationCondition>& clause,
            const std::optional<SpelledName>& name,
            const std::optional<ComptimeParameterList>& params,
            const std::vector<ID>& args,
            std::optional<ID> owner,
            SourceRange site
        ) {
            if (params && !requirements(*params, args, site, owner)) return false;
            if (!clause) return true;
            const auto answer = evaluateCondition(ref, clause->expression, owner, params, args);
            const auto& node = ast(ref.file).decls[ref.declaration.index].syntax;
            if (const auto* fn = std::get_if<FunctionDecl>(&node); fn && fn->body) markBranch(ast(ref.file).stmts[fn->body->index].source, answer.value_or(false));
            if (const auto* op = std::get_if<OperatorDecl>(&node); op && op->body) markBranch(ast(ref.file).stmts[op->body->index].source, answer.value_or(false));
            if (answer.value_or(false)) return true;
            const auto at = ast(ref.file).exprs[clause->expression.index].source;
            if (!params && (!owner || result.table[*owner].parts.empty())) site = clause->at.source;
            if (conditionErrors.emplace(site.file, site.begin, at.file, at.begin).second) {
                const auto spelling = name ? std::string(interner.text(name->symbol)) : "declaration";
                result.diagnostics.push_back({
                    "type.declaration-condition",
                    "The condition of '" + spelling + (answer ? "' is false for these arguments." : "' must be known at compile time."),
                    site,
                    at
                });
            }
            return false;
        }

        inline bool permittedType(ID owner, SourceRange site) {
            if (!concreteType(owner)) return true;
            const auto* members = membersOf(owner);
            if (!members) return true;
            bool allowed = true;
            bool conditional = false;
            for (auto ref : members->blocks) {
                const auto& node = ast(ref.file).decls[ref.declaration.index].syntax;
                const auto& args = result.table[owner].parts;
                if (const auto* rec = std::get_if<TypeDecl>(&node)) {
                    conditional |= rec->condition.has_value();
                    allowed &= permits(ref, rec->condition, rec->name, rec->parameters, args, owner, site);
                }
                else if (const auto* en = std::get_if<EnumDecl>(&node)) {
                    conditional |= en->condition.has_value();
                    allowed &= permits(ref, en->condition, en->name, en->parameters, args, owner, site);
                }
            }
            if (conditional) for (auto ref : members->blocks) {
                const auto& node = ast(ref.file).decls[ref.declaration.index].syntax;
                const auto* rec = std::get_if<TypeDecl>(&node);
                markBranch(rec ? rec->body.at.source : std::get<EnumDecl>(node).body.at.source, allowed);
            }
            return allowed;
        }

        inline bool permittedComponents(ID id, SourceRange site) {
            const auto& type = result.table[id];
            if (rejectedTypes.contains(id)) return false;
            if (type.form == TypeForm::Nominal && !permittedType(id, site)) return false;
            return std::ranges::all_of(type.parts, [&](ID part) { return permittedComponents(part, site); });
        }

        inline ID appliedType(FileID file, const NameUse* name, const ComptimeArgumentList& args) {
            if (name && name->target.kind == "CKeywordType")
                return fail(args.at.source, "type.argument-count", "A C keyword type takes no compile-time arguments.");
            const auto* ref = identity(name);
            if (!ref) return deferred;
            const Site key{ref->file, ref->declaration.index};
            const auto& node = ast(ref->file).decls[ref->declaration.index].syntax;
            const auto* rec = std::get_if<TypeDecl>(&node);
            const auto* enumeration = std::get_if<EnumDecl>(&node);
            if (std::holds_alternative<TraitDecl>(node) || (std::holds_alternative<AliasDecl>(node) && std::get<AliasDecl>(node).trait))
                return traitApplication(file, *ref, args);
            if (!rec && !enumeration) return deferred;
            const auto& n = rec ? rec->name : enumeration->name;
            const auto& declared = rec ? rec->parameters : enumeration->parameters;
            if (!n || !declared) return deferred;
            const auto& params = *declared;
            collectParameters(key, params, typeParameters);
            if (!typeParameters.contains(key)) return deferred;
            auto shape = result.table[nominal(*ref, *n)];
            const auto& generic = typeParameters.at(key);
            shape.parts.resize(params.items.size(), deferred);
            std::vector<bool> supplied(shape.parts.size());
            std::vector<ID> patterns(current ? shape.parts.size() : 0, deferred);
            if (auto issue = explicitArguments(file, args, params, generic, shape.parts, supplied, {}, {}, nullptr, &patterns)) return *issue;
            for (std::size_t i = 0; i < shape.parts.size(); ++i) {
                if (shape.parts[i] != deferred) continue;
                if (params.items[i].defaults.empty())
                    return fail(args.at.source, "type.deduction-missing", "Supply the missing compile-time argument.");
                shape.parts[i] = defaultArgument(params, generic, shape.parts, i);
                if (shape.parts[i].index <= inferred.index) return shape.parts[i];
            }
            const auto id = result.table.intern(std::move(shape));
            if (current) {
                auto pattern = result.table[id];
                for (std::size_t i = 0; i < patterns.size(); ++i)
                    if (patterns[i] != deferred) pattern.parts[i] = patterns[i];
                local.applicationPatterns[{file, args.at.source.begin}] = result.table.intern(std::move(pattern));
            }
            instantiationSites.try_emplace(id, args.at.source);
            if (collectingImplementations) {
                pendingTypes.emplace_back(id, args.at.source);
                return id;
            }
            return permittedType(id, args.at.source) ? id : error;
        }
        inline std::optional<std::pair<TypeOrExpr, bool>> dupQuery(FileID file, ExprID id) const {
            const auto* p = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax);
            if (!p || !p->segment.name) return {};
            const auto name = interner.text(p->segment.name->symbol);
            if (name != "dup_auto" && name != "dup_void") return {};
            if (const auto* base = std::get_if<ExprID>(&p->base)) {
                const auto* scope = std::get_if<PathExpr>(&ast(file).exprs[base->index].syntax);
                if (scope && scope->segment.name && interner.text(scope->segment.name->symbol) == "type") return std::pair{scope->base, name == "dup_auto"};
            }
            if (const auto* base = std::get_if<TypeID>(&p->base)) {
                const auto* scope = std::get_if<PathType>(&ast(file).types[base->index].syntax);
                if (scope && scope->segment.name && interner.text(scope->segment.name->symbol) == "type") return std::pair{TypeOrExpr{scope->base}, name == "dup_auto"};
            }
            return {};
        }
        inline std::optional<bool> dupCondition(FileID file, ExprID expr, ID owner) {
            const auto& node = ast(file).exprs[expr.index];
            if (auto q = dupQuery(file, expr)) {
                const auto type = specializeType(owner, typeArgument(file, q->first));
                if (evaluatingDup.contains(type) || (result.table[type].declaration == result.table[owner].declaration && !result.table[type].parts.empty() && !hasTypeArgument(owner, type))) {
                    if (circularDup.emplace(file, expr.index).second) fail(node.source, "own.dup-cycle", "This condition depends on the dup mode it defines.");
                    return false;
                }
                if (type.index <= inferred.index) return {};
                return duplication(type) == (q->second ? DupMode::Implicit : DupMode::Disabled);
            }
            if (const auto* g = std::get_if<GroupExpr>(&node.syntax)) return dupCondition(file, g->expression, owner);
            if (const auto* p = std::get_if<PrefixExpr>(&node.syntax); p && interner.text(p->operation) == "!") {
                auto v = dupCondition(file, p->operand, owner);
                if (v) return !*v;
            }
            if (const auto* b = std::get_if<BinaryExpr>(&node.syntax)) {
                const auto op = interner.text(b->operation);
                if (op == "&&" || op == "||") {
                    auto left = dupCondition(file, b->left, owner);
                    if (left && (*left == (op == "||"))) return left;
                    if (left) return dupCondition(file, b->right, owner);
                }
            }
            if (const auto* test = std::get_if<ComparisonExpr>(&node.syntax)) {
                const auto* left = std::get_if<ExprID>(&test->left);
                const auto* right = std::get_if<ExprID>(&test->right);
                const auto op = interner.text(test->operation);
                if ((op == "==" || op == "!=") && (!left || !right || namesType(file, *left) || namesType(file, *right))) {
                    const auto a = specializeType(owner, typeArgument(file, test->left));
                    const auto b = specializeType(owner, typeArgument(file, test->right));
                    if (concreteType(a) && concreteType(b)) return (a == b) == (op == "==");
                } else if (left && right) {
                    auto constants = literals(file);
                    if (constants.matches(*left) && constants.matches(*right)) constants.compare(expr, *left, *right, op);
                }
            }
            const auto* literal = std::get_if<LiteralExpr>(&node.syntax);
            if (const auto* name = std::get_if<NameExpr>(&node.syntax); name && name->name) {
                const auto word = interner.text(name->name->symbol);
                if (word == "true" || word == "false") return word == "true";
            }
            if (literal && interner.text(literal->spelling) == "true") return true;
            if (literal && interner.text(literal->spelling) == "false") return false;
            if (auto value = record(file, expr).constantBits) return *value != 0;
            return {};
        }
        inline bool concreteType(ID id) const {
            const auto& shape = result.table[id];
            if (
                id.index <= inferred.index
                || shape.form == TypeForm::Parameter
                || shape.form == TypeForm::ValueParameter
                || shape.lengthParameter
                || shape.lengthExpression
                || (shape.form == TypeForm::Nominal && shape.parts.empty() && shape.declaration && typeParameters.contains(*shape.declaration))
            ) return false;
            return std::ranges::all_of(shape.parts, [&](ID part) { return concreteType(part); })
                && std::ranges::all_of(shape.captures, [&](ID capture) { return concreteType(capture); });
        }
        inline bool hasTypeArgument(ID owner, ID argument) const {
            return std::ranges::any_of(
                result.table[owner].parts,
                [&](ID part) {
                    return part == argument || hasTypeArgument(part, argument);
                }
            );
        }
        inline DupMode duplication(ID id) {
            id = result.table.valueType(id);
            if (auto it = result.duplication.find(id); it != result.duplication.end()) return it->second;
            // Recursive by-value records are diagnosed by layout checking.
            auto& mode = result.duplication[id] = DupMode::Explicit;
            const auto shape = result.table[id];
            switch (shape.form) {
                case TypeForm::Array: case TypeForm::Nullable: return mode = duplication(shape.parts.front());
                case TypeForm::Closure:
                    if (shape.captures.empty()) return mode = DupMode::Implicit;
                    return mode = std::ranges::any_of(shape.captures, [&](ID cap) { return duplication(cap) == DupMode::Disabled; }) ? DupMode::Disabled : DupMode::Explicit;
                case TypeForm::TraitImplementation: case TypeForm::Primitive: case TypeForm::Literal: case TypeForm::Slice:
                case TypeForm::Pointer: case TypeForm::Range: case TypeForm::InclusiveRange: return mode = DupMode::Implicit;
                case TypeForm::Iterator: return mode = DupMode::Disabled;
                case TypeForm::Nominal: break;
                default: return mode;
            }
            const auto* members = membersOf(id);
            if (!members || !concreteType(id)) return mode;
            if (instantiationSites.contains(id) && !permittedType(id, instantiationSites.at(id))) return mode;
            bool disabled = !members->destructors.empty(), automatic = true;
            auto child = [&](ID type) {
                const auto item = duplication(type);
                disabled |= item == DupMode::Disabled;
                automatic &= item == DupMode::Implicit;
            };
            // A by-value cycle through an expanding instantiation cannot produce a finite layout.
            for (auto parent : evaluatingDup) if (
                result.table[parent].declaration == shape.declaration
                && !hasTypeArgument(parent, id)
            ) {
                if (instantiationSites.contains(parent)) fail(instantiationSites.at(parent), "type.layout-cycle", "This instantiation has a recursive by-value field.");
                return mode;
            }
            evaluatingDup.insert(id);
            for (auto field : members->fields) {
                const auto concrete = specializeType(id, declarationType(field));
                result.fieldTypes[{id, field.file, field.declaration.index, field.declarator}] = concrete;
                if (permittedComponents(concrete, fieldBinding(field).at.source)) child(concrete);
            }
            for (auto ref : members->blocks) {
                const auto* e = std::get_if<EnumDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                if (!e) continue;
                for (const auto& item : e->body.variants) {
                    const auto* v = std::get_if<Variant>(&item);
                    if (v && v->payload) {
                        const auto payload = specializeType(id, type(ref.file, *v->payload));
                        child(payload);
                        if (duplication(payload) != DupMode::Implicit && result.table[enumTag(*members)].name == "void")
                            fail(v->at.source, "own.untagged-payload", "An untagged payload must have implicit dup.");
                    }
                }
                if (result.table[enumTag(*members)].name == "void") mode = DupMode::Implicit;
            }
            if (!members->duplications.empty()) {
                const auto ref = members->duplications.front();
                const auto& node = ast(ref.file).decls[ref.declaration.index];
                const auto& d = std::get<DupDecl>(node.syntax);
                const auto applies = d.condition ? dupCondition(ref.file, d.condition->expression, id) : std::optional{true};
                if (!applies) fail(node.source, "own.dup-condition", "The dup condition must evaluate to a compile-time boolean for this type.");
                if (d.mode && applies.value_or(false)) {
                    if (interner.text(*d.mode) == "void") disabled = true;
                    else if (disabled || !automatic) fail(instantiationSites.contains(id) ? instantiationSites.at(id) : node.source, "own.invalid-auto-dup", "Implicit dup requires implicit dup for every component and no destructor.");
                    else mode = DupMode::Implicit;
                }
            }
            evaluatingDup.erase(id);
            return disabled ? mode = DupMode::Disabled : mode;
        }

        inline ID declarationType(DeclarationRef ref) {
            const auto [file, id, slot] = ref;
            const Key key{file, id.index, slot};
            const auto& node = ast(file).decls[id.index];
            auto& state = scope(node.source);
            if (const auto it = state.declared.find(key); it != state.declared.end()) return it->second;
            if (!state.active.insert(key).second)
                return fail(node.source, "type.declaration-cycle", "The type of this declaration depends on itself.");
            const auto& syntax = node.syntax;
            ID answer = deferred;
            if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                if (!alias->parameters) {
                    answer = type(file, alias->target);
                    if (alias->trait) answer = traitAlias(answer);
                }
            }
            else if (const auto* trait = std::get_if<TraitDecl>(&syntax)) {
                if (trait->name && !trait->parameters)
                    answer = result.table.intern({TypeForm::Trait, std::string(interner.text(trait->name->symbol)), {}, {}, Site{file, id.index}});
            }
            else if (const auto* named = std::get_if<TypeDecl>(&syntax)) {
                if (named->name && !named->parameters) answer = nominal(ref, *named->name);
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                if (enumeration->name && !enumeration->parameters) answer = nominal(ref, *enumeration->name);
            }
            else if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                if (!fn->comptimeParameters)
                    answer = signature(file, fn->result, fn->parameters, TypeForm::Closure, ownerType(file, id));
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&syntax); op && !op->comptimeParameters && !op->condition) {
                const auto returns = op->result ? op->result : op->operation.conversion;
                if (returns) answer = signature(file, *returns, op->parameters, TypeForm::Closure, ownerType(file, id));
            }
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) answer = valueTypeAt(type(file, fields->type), ast(file).types[fields->type.index].source);
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                const auto& item = vars->declarators[slot];
                if (!item.comptimeParameters) {
                    answer = valueTypeAt(type(file, vars->type), ast(file).types[vars->type.index].source);
                    const auto value = result.table.valueType(answer);
                    if (value == inferred || result.table.inferredArray(value)) {
                        state.initialized.insert(key);
                        auto initial = constantExpression(file, item.initializer, {value, writtenPattern(file, vars->type, answer)});
                        const auto* assignment = std::get_if<AssignmentExpr>(&ast(file).exprs[ungroup(file, item.initializer).index].syntax);
                        if (assignment && interner.text(assignment->operation) == ":=" && result.table[initial].name == "void")
                            initial = fail(item.at.source, "own.transfer-value", "A transfer does not produce a value to bind.");
                        answer = result.table[answer].form == TypeForm::Mutable ? result.table.wrap(TypeForm::Mutable, initial) : initial;
                    }
                }
            }
            state.active.erase(key);
            state.declared.emplace(key, answer);
            return answer;
        }

        inline ID resolved(const NameUse* entry, bool asType, ID expected) {
            if (!entry || !entry->name) return deferred;
            const auto& target = entry->target;
            const auto word = interner.text(*entry->name);
            if (target.status == NameStatus::Error) return error;
            if (target.status == NameStatus::Builtin) {
                if (asType && detail::isPrimitiveTypeName(word)) return result.table.primitive(word);
                if (!asType && (word == "true" || word == "false")) return result.table.primitive("bool");
                return fail(entry->range, "type.name-category", "A type name cannot be used as a value here.");
            }
            if (target.identity && std::holds_alternative<ModuleID>(*target.identity))
                return fail(entry->range, "type.name-category", "This name denotes a module.");
            if (target.identity) {
                if (const auto* keyword = std::get_if<CKeywordType>(&*target.identity))
                    return asType ?
                        result.table.primitive(keyword->primitive)
                        : fail(entry->range, "type.name-category", "A type name cannot be used as a value here.");
            }
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                const bool isType = std::holds_alternative<TypeDecl>(decl)
                    || std::holds_alternative<EnumDecl>(decl)
                    || std::holds_alternative<AliasDecl>(decl)
                    || std::holds_alternative<TraitDecl>(decl);
                if (asType != isType && target.kind != "variant")
                    return fail(entry->range, "type.name-category", asType ? "This name does not denote a type." : "This name does not denote a value.");
                return declarationType(*ref);
            }
            if (target.status == NameStatus::Local && target.binding) {
                const auto& bindings = lexicalBindings(*entry);
                if (auto it = bindings.find({target.binding->file, target.binding->begin}); it != bindings.end()) {
                    if (const auto value = valueBinding(entry); value != deferred)
                        return asType ? fail(entry->range, "type.name-category", "A compile-time value is not a type.") : result.table[value].parts.front();
                    if ((target.kind == "alias" || target.kind == "comptime-parameter") != asType) return fail(entry->range, "type.name-category", "The name has the wrong category here.");
                    return specializeBinding(it->second, entry->range);
                }
            }
            if (target.status == NameStatus::None) {
                const auto& shape = result.table[expected];
                if (shape.declaration) {
                    const auto it = index.members.find(*shape.declaration);
                    if (it != index.members.end() && !it->second.complete) return deferred;
                }
                return fail(entry->range, "type.unknown-name", "No binding for '" + std::string(word) + "' in this context.");
            }
            return deferred;
        }

        inline void warnExplicitMutableVoid(FileID file, TypeOrExpr operand, SourceRange at) {
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                auto typeID = *id;
                while (const auto* group = std::get_if<GroupType>(&ast(file).types[typeID.index].syntax)) typeID = group->type;
                const auto* token = std::get_if<BuiltinType>(&ast(file).types[typeID.index].syntax);
                if (!token || interner.text(token->spelling) != "void") return;
            }
            else {
                const auto& node = ast(file).exprs[ungroup(file, std::get<ExprID>(operand)).index];
                const auto* token = std::get_if<LiteralExpr>(&node.syntax);
                if (!token || interner.text(token->spelling) != "void") return;
            }
            if (mutableVoidWarnings.emplace(file, at.begin).second)
                result.diagnostics.push_back({"type.redundant-void-mutability", "The '!' on void has no effect.", at, {}, DiagnosticSeverity::Warning});
        }

        inline std::optional<TypeOrExpr> reflectionBase(FileID file, TypeOrExpr base, std::string_view space = "type") const {
            return std::visit(
                [&](auto part) -> std::optional<TypeOrExpr> {
                    if constexpr (std::is_same_v<decltype(part), TypeID>) {
                        const auto* scope = std::get_if<PathType>(&ast(file).types[part.index].syntax);
                        if (scope && scope->segment.name && interner.text(scope->segment.name->symbol) == space) return scope->base;
                    }
                    else {
                        const auto* scope = std::get_if<PathExpr>(&ast(file).exprs[part.index].syntax);
                        if (scope && scope->segment.name && interner.text(scope->segment.name->symbol) == space) return scope->base;
                    }
                    return {};
                },
                base
            );
        }

        inline ID reflectionType(FileID file, TypeOrExpr base) {
            if (
                const auto expr = std::get_if<ExprID>(&base);
                expr
                && !namesType(file, *expr)
                && (use(file, *expr) && use(file, *expr)->target.binding)
            ) return expression(file, *expr);
            return typeArgument(file, base);
        }

        inline std::optional<ID> reflectedElement(FileID file, TypeOrExpr base, const PathSegment& segment) {
            if (!segment.name || interner.text(segment.name->symbol) != "ElementType") return {};
            const auto subject = reflectionBase(file, base);
            if (!subject) return {};
            const auto owner = reflectionType(file, *subject);
            if (!concreteType(owner)) return deferred;
            const auto& t = result.table[owner];
            if (t.form == TypeForm::Array) return t.parts.front();
            return fail(segment.name->at.source, "type.array-reflection", "ElementType requires an array type.");
        }

        inline ID typeArgument(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) return type(file, *id);
            const auto id = std::get<ExprID>(operand);
            const auto& node = ast(file).exprs[id.index];
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&node.syntax)) return type(file, wrapped->type);
            if (const auto* group = std::get_if<GroupExpr>(&node.syntax)) return typeArgument(file, group->expression);
            if (const auto* literal = std::get_if<LiteralExpr>(&node.syntax); literal && interner.text(literal->spelling) == "void")
                return result.table.primitive("void");
            if (const auto* path = std::get_if<PathExpr>(&node.syntax))
                if (auto element = reflectedElement(file, path->base, path->segment)) return *element;
            if (const auto* args = typeArguments(file, id)) return appliedType(file, use(file, id), *args);
            if (std::holds_alternative<NameExpr>(node.syntax) || std::holds_alternative<PathExpr>(node.syntax))
                return resolved(use(file, id), true, deferred);
            // The parser preserves ambiguous type/value syntax until the parameter category is known.
            if (const auto* postfix = std::get_if<PostfixExpr>(&node.syntax); postfix && interner.text(postfix->operation) == "!") {
                warnExplicitMutableVoid(file, postfix->operand, node.source);
                return result.table.wrap(TypeForm::Mutable, typeArgument(file, postfix->operand));
            }
            if (const auto* array = std::get_if<IndexExpr>(&node.syntax); array && !array->slice)
                return arrayType(file, typeArgument(file, array->operand), array->index);
            if (const auto* range = std::get_if<RangeExpr>(&node.syntax); range && range->first && range->last)
                return rangeType(node.source, typeArgument(file, *range->first), typeArgument(file, *range->last), range->inclusive);
            if (const auto* fn = std::get_if<CallExpr>(&node.syntax)) {
                SemanticType shape{TypeForm::Function, {}, {typeArgument(file, fn->callee)}};
                for (const auto& arg : fn->arguments.items) {
                    if (!arg.value || arg.name || arg.expansion || arg.useDefault)
                        return fail(arg.at.source, "type.argument-type", "A function type requires parameter types here.");
                    auto value = *arg.value;
                    const auto* prefix = std::get_if<PrefixExpr>(&ast(file).exprs[value.index].syntax);
                    const bool transfer = prefix && interner.text(prefix->operation) == "~";
                    shape.transfers.push_back(transfer);
                    shape.parts.push_back(typeArgument(file, transfer ? prefix->operand : value));
                }
                return callableType(std::move(shape));
            }
            return fail(node.source, "type.argument-type", "This compile-time argument must be a type.");
        }

        inline ID type(FileID file, TypeID id) {
            const Site key{file, id.index};
            auto& syntaxTypes = scope(ast(file).types[id.index].source).syntaxTypes;
            if (const auto found = syntaxTypes.find(key); found != syntaxTypes.end()) return found->second;
            auto resolvedType = readType(file, id);
            syntaxTypes.emplace(key, resolvedType);
            return resolvedType;
        }
        inline ID readType(FileID file, TypeID id) {
            const auto& node = ast(file).types[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorType>(syntax) || index.files.at(file)->hasError(node.source)) return error;
            if (const auto* builtin = std::get_if<BuiltinType>(&syntax)) {
                const auto name = interner.text(builtin->spelling);
                return name == "auto" ? inferred : result.table.primitive(name);
            }
            if (const auto* of = std::get_if<TypeOf>(&syntax)) {
                const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[of->expression.index].syntax);
                if (literal && interner.text(literal->spelling) == "self" && current && current->trait && current->owner && current->contains(node.source))
                    return current->defaultMethod ? traitSelf(*current->trait) : *current->owner;
                return expression(file, of->expression);
            }
            if (const auto* named = std::get_if<NamedType>(&syntax))
                return named->arguments ? appliedType(file, use(file, id), *named->arguments) : resolved(use(file, id), true, deferred);
            if (const auto* path = std::get_if<PathType>(&syntax)) {
                if (auto element = reflectedElement(file, path->base, path->segment)) return *element;
                return path->segment.arguments ? appliedType(file, use(file, id), *path->segment.arguments) : resolved(use(file, id), true, deferred);
            }
            if (const auto* group = std::get_if<GroupType>(&syntax)) return type(file, group->type);
            if (const auto* combined = std::get_if<TraitCombinationType>(&syntax))
                return combination(interner.text(combined->operation), type(file, combined->left), type(file, combined->right));
            if (const auto* qual = std::get_if<QualifierType>(&syntax)) {
                const auto op = interner.text(qual->qualifier);
                if (op != "!" && op != "?" && op != "*") return deferred;
                const auto operand = typeArgument(file, qual->type);
                const auto base = result.table.valueType(operand);
                if (op == "*" && result.table[base].form == TypeForm::Trait && !validPointee(base, node.source)) return error;
                if (op == "*" && result.table[base].form == TypeForm::TraitCombination)
                    return fail(node.source, "type.trait-pointer", "A trait pointer must identify one concrete trait.");
                if (result.table[operand].name == "^")
                    return fail(node.source, "type.noreturn-attribute", "NoReturn only appears as a direct return type.");
                if (
                    op == "?"
                    && operand != error
                    && operand != deferred
                    && result.table[operand].form != TypeForm::Pointer
                    && result.table[operand].form != TypeForm::Closure
                )
                    return fail(node.source, "type.nullable-type", "Only a pointer or a closure without captures can be nullable.");
                return result.table.wrap(op == "!" ? TypeForm::Mutable : op == "?" ? TypeForm::Nullable : TypeForm::Pointer, operand);
            }
            if (const auto* range = std::get_if<RangeType>(&syntax)) {
                return rangeType(node.source, type(file, range->first), type(file, range->last), range->inclusive);
            }
            if (const auto* slice = std::get_if<SliceType>(&syntax)) return result.table.wrap(TypeForm::Slice, typeArgument(file, slice->element));
            if (const auto* array = std::get_if<ArrayType>(&syntax)) {
                auto element = valueTypeAt(typeArgument(file, array->element), node.source);
                if (array->inferLength) return result.table.wrap(TypeForm::Array, element);
                return array->length ? arrayType(file, element, *array->length) : deferred;
            }
            if (const auto* iterator = std::get_if<IteratorType>(&syntax)) {
                const auto yielded = typeArgument(file, iterator->yielded);
                const auto returned = type(file, iterator->returned);
                if (yielded == error || returned == error) return error;
                if (yielded == deferred || returned == deferred) return deferred;
                return result.table.intern({TypeForm::Iterator, {}, {yielded, returned}});
            }
            if (const auto* fn = std::get_if<FunctionType>(&syntax)) return signature(file, fn->result, fn->parameters, TypeForm::Function);
            if (const auto* fn = std::get_if<ClosureType>(&syntax)) {
                const auto sig = signature(file, fn->result, fn->parameters, TypeForm::Closure);
                if (sig.index <= inferred.index || fn->captures.empty()) return sig;
                auto shape = result.table[sig];
                for (auto c : fn->captures) shape.captures.push_back(type(file, c));
                return result.table.intern(std::move(shape));
            }
            return deferred;
        }

        inline ID arrayLengthValue(FileID file, ExprID bound) {
            const auto type = constantExpression(file, bound, fixedType(deferred));
            if (type == error) return error;
            if (type == deferred || type == inferred) return deferred;
            const auto at = ast(file).exprs[bound.index].source;
            if (!integerType(type) || !result.table[type].name.starts_with('u'))
                return fail(at, "type.array-length", "An array length must be an unsigned integer.");
            if (const auto bits = record(file, bound).constantBits) return result.table.valueArgument(type, *bits);
            if (pendingConstant(file, bound)) return deferred;
            return fail(at, "type.array-length", "An array length must be known at compile time.");
        }

        std::map<ArrayLengthExpression, std::optional<ID>> evaluatedLengths;
        inline ID evaluateArrayLength(const ArrayLengthExpression& bound) {
            const ExprID expr{bound.expression};
            const auto at = ast(bound.file).exprs[expr.index].source;
            auto [it, fresh] = evaluatedLengths.try_emplace(bound);
            if (!fresh) {
                if (it->second) return *it->second;
                return fail(at, "type.array-length", "This array length depends on itself.");
            }
            if (constantCallers.size() >= maxConstantDepth) {
                it->second = fail(at, "type.constant-depth", "Too many nested instantiations while evaluating this array length.");
                return error;
            }
            FunctionInstance evaluation{at, {}, {}, {}, {}};
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            for (const auto& [offset, argument] : bound.bindings)
                local.bindings.emplace(Site{bound.file, offset}, argument);
            const auto savedWrapping = std::exchange(wrapping, false);
            it->second = runtimeInput(bound.file, expr) ?
                fail(at, "type.array-length", "An array length must be known at compile time.")
                : arrayLengthValue(bound.file, expr);
            wrapping = savedWrapping;
            local = std::move(callerScope);
            current = caller;
            constantCallers.pop_back();
            return *it->second;
        }

        inline ID arrayType(FileID file, ID element, ExprID bound) {
            if (element == deferred || element == error) return element;
            const auto at = ast(file).exprs[bound.index].source;
            const auto* direct = use(file, ungroup(file, bound));
            if (
                const auto parameter = valueBinding(direct);
                result.table[parameter].form == TypeForm::ValueParameter
                && std::holds_alternative<NameExpr>(ast(file).exprs[ungroup(file, bound).index].syntax)
            ) {
                const auto t = result.table[parameter].parts.front();
                SemanticType array{TypeForm::Array, {}, {element}};
                // In <type U, U N>, N can deduce a length before U is known.
                // Recheck the original bound after substitution, just like N + 1.
                if (result.table[t].form == TypeForm::Parameter)
                    array.lengthExpression = ArrayLengthExpression{file, bound.index, {{direct->target.binding->begin, parameter}}};
                else if (!integerType(t) || !result.table[t].name.starts_with('u'))
                    return fail(at, "type.array-length", "An array length must be an unsigned integer.");
                array.lengthParameter = parameter;
                return result.table.intern(std::move(array));
            }
            ArrayLengthExpression expression{file, bound.index, {}};
            bool dependent = false;
            const auto& uses = parameterUses.at(file);
            auto first = std::ranges::lower_bound(uses, at.begin, {}, [](const NameUse* name) { return name->range.begin; });
            for (; first != uses.end() && (*first)->range.begin < at.end; ++first) {
                const auto& name = **first;
                if (name.range.end > at.end || (constantSlot && name.declarator && constantSlot != name.declarator)) continue;
                const auto where = *name.target.binding;
                if (where.file != file || (at.begin <= where.begin && where.begin < at.end)) continue;
                const auto& bindings = lexicalBindings(name);
                const auto param = bindings.find({file, where.begin});
                if (param == bindings.end()) continue;
                const auto argument = specializeBinding(param->second, name.range);
                expression.bindings.emplace(where.begin, argument);
                dependent |= !concreteType(argument);
            }
            if (dependent) {
                SemanticType array{TypeForm::Array, {}, {element}};
                array.lengthExpression = std::move(expression);
                return result.table.intern(std::move(array));
            }
            const auto value = arrayLengthValue(file, bound);
            if (value.index <= inferred.index) return value;
            return result.table.wrap(TypeForm::Array, element, result.table[value].bits);
        }

        inline ID rangeType(SourceRange at, ID first, ID last, bool inclusive) {
            if (first == error || last == error) return error;
            if (first == deferred || last == deferred) return deferred;
            if (first != last || (!integerType(first) && result.table[first].form != TypeForm::Parameter))
                return fail(at, "type.range-bounds", "Both range bounds must have the same integer type.");
            return result.table.wrap(inclusive ? TypeForm::InclusiveRange : TypeForm::Range, first);
        }

        enum struct ExpressionUse {
            Value,
            Consuming,
            Index,
            MutablePlace,
            Projection,
            Discarded,
            Callee
        };

        inline bool childDiverges(FileID file, const ExprSyntax& syntax) {
            const auto diverges = [&](ExprID id) { return result.table[record(file, id).type].name == "^"; };
            if (const auto* call = std::get_if<CallExpr>(&syntax))
                return diverges(call->callee) || std::ranges::any_of(call->arguments.items, [&](const auto& arg) { return arg.value && diverges(*arg.value); });
            if (const auto* assign = std::get_if<AssignmentExpr>(&syntax)) return diverges(assign->left) || diverges(assign->right);
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                if (diverges(binary->left)) return true;
                const auto op = interner.text(binary->operation);
                if (op == "&&" || op == "||") {
                    const auto constant = record(file, binary->left).constantBits;
                    if (!constant || (*constant != 0) != (op == "&&")) return false;
                }
                return diverges(binary->right);
            }
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) return diverges(prefix->operand);
            if (const auto* post = std::get_if<PostfixExpr>(&syntax)) return diverges(post->operand);
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) return diverges(member->operand);
            if (const auto* subscript = std::get_if<IndexExpr>(&syntax)) return diverges(subscript->operand) || diverges(subscript->index);
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return diverges(cast->operand);
            if (const auto* compare = std::get_if<ComparisonExpr>(&syntax)) {
                const auto* a = std::get_if<ExprID>(&compare->left);
                const auto* b = std::get_if<ExprID>(&compare->right);
                return (a && diverges(*a)) || (b && diverges(*b));
            }
            if (const auto* range = std::get_if<RangeExpr>(&syntax)) return (range->first && diverges(*range->first)) || (range->last && diverges(*range->last));
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) return diverges(branch->head.condition);
            if (const auto* match = std::get_if<MatchExpr>(&syntax)) return diverges(match->scrutinee);
            if (const auto* init = std::get_if<InitializerExpr>(&syntax))
                return std::ranges::any_of(init->items, [&](const auto& item) { return item.value && diverges(*item.value); });
            return false;
        }

        inline ID expression(FileID file, ExprID id, Expected context = fixedType(deferred), bool exact = false, ExpressionUse use = ExpressionUse::Value) {
            const auto at = ast(file).exprs[id.index].source;
            record(file, id).selectedBranch.reset();
            record(file, id).constantValue.reset();
            record(file, id).constantBits.reset();
            auto expected = result.table.valueType(context.type);
            const auto pattern = result.table.valueType(context.pattern);
            auto actual = expected == error || index.files.at(file)->hasError(at) ? error : infer(file, id, {expected, pattern}, use);
            if (actual != error && childDiverges(file, ast(file).exprs[id.index].syntax)) actual = result.table.primitive("^");
            const auto& shape = result.table[actual];
            if (use == ExpressionUse::Index && (shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange)) {
                if (!result.table.accepts(expected, shape.parts.front(), false))
                    actual = fail(at, "type.slice-bounds", "The range bounds must be implicitly convertible to usize.");
                expected = deferred;
            }
            return finish(file, id, actual, expected, exact);
        }

        inline ID finish(FileID file, ExprID id, ID actual, ID expected, bool exact) {
            const auto at = ast(file).exprs[id.index].source;
            expected = result.table.valueType(expected);
            actual = result.table.valueType(actual);
            if (result.table[actual].name != "^" && !result.table.accepts(expected, actual, exact))
                actual = fail(at, "type.mismatch", "Expected " + result.table.spelling(expected) + ", got " + result.table.spelling(actual) + ".");
            auto& checked = record(file, id);
            checked.type = actual;
            checked.expected = expected;
            checked.category = actual == deferred || actual == error ? ValueCategory::Unknown : category(file, id);
            checked.conversions.clear();
            if (
                evaluatingDefault
                && !evaluatingDefault->address
                && (checked.stringSliceLength || (checked.constantValue && result.table[*checked.constantValue].address))
            ) {
                if (evaluatingDefault->contains(at)) evaluatingDefault->address = at;
            }
            if (
                expected != deferred
                && expected != inferred
                && actual != expected
                && actual != error
                && actual != deferred
                && result.table[actual].name != "^"
                && !result.table.matchesArray(expected, actual)
            ) {
                const auto& to = result.table[expected];
                const auto& from = result.table[actual];
                const bool nullable = to.form == TypeForm::Nullable && from.form != TypeForm::Nullable;
                const auto base = nullable ? to.parts.front() : expected;
                if (base != actual) checked.conversions.push_back({to.form == TypeForm::Primitive ? "widen" : "removeMutability", base});
                if (nullable) checked.conversions.push_back({"nullable", expected});
            }
            if (actual == error) {
                checked.constantValue.reset();
                checked.constantBits.reset();
                checked.stringSliceLength.reset();
            }
            return actual;
        }

        // A dependent path can start with either a type expression or a
        // value. Its base supplies a static type only, never a bound receiver.
        inline ID pathOwner(FileID file, ExprID id, const PathExpr& path) {
            auto& owner = record(file, id).pathOwner;
            if (owner) return *owner;
            const auto* base = std::get_if<ExprID>(&path.base);
            if (base && !namesType(file, *base) && !std::holds_alternative<TypeOperandExpr>(ast(file).exprs[base->index].syntax)) {
                const auto previous = std::exchange(pathBase, ast(file).exprs[base->index].source);
                owner = result.table.withoutOuterAttributes(expression(file, *base));
                pathBase = previous;
            }
            else owner = typeArgument(file, path.base);
            return *owner;
        }

        inline ID dependentMember(FileID file, ExprID id, const PathExpr& path) {
            const auto& name = *path.segment.name;
            const auto at = name.at.source;
            const auto owner = pathOwner(file, id, path);
            const auto& shape = result.table[owner];
            const auto* base = std::get_if<ExprID>(&path.base);
            const auto* baseName = base ? use(file, *base) : nullptr;
            if (
                shape.form == TypeForm::Trait
                || shape.form == TypeForm::TraitCombination
                || (baseName && baseName->target.kind == "TraitDecl")
            )
                return fail(at, "type.trait-path", "Select a trait implementation before naming a method.");
            if (owner == error || owner == deferred) return owner;
            auto& checked = record(file, id);
            if (shape.form == TypeForm::TraitImplementation && base) {
                checked.traitReceiver = record(file, ungroup(file, *base)).traitReceiver;
                return traitMember(checked, name, shape.parts[0], shape.parts[1], checked.traitReceiver.has_value());
            }
            if (shape.form == TypeForm::Pointer)
                return fail(at, "type.pointer-member", "Reach the member through the pointee type.");
            if (const auto* members = membersOf(owner)) {
                const auto found = members->names.find(name.symbol);
                if (found != members->names.end()) {
                    if (found->second.kind != "method") return deferred;
                    if (!memberVisible(*members, name.symbol, at)) return fail(at, "type.private-field", "This member is private here.");
                    const auto ref = *identityOf(found->second);
                    checked.target = ref;
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
                    if (fn.comptimeParameters) return deferred;
                    if (path.segment.arguments) return fail(at, "type.argument-count", "This function has no compile-time parameters.");
                    if (shape.parts.empty()) return declarationType(ref);
                    return instantiateMethod(file, id, at, ref, fn, owner);
                }
                if (!members->completeBody) return deferred;
            }
            if (shape.form != TypeForm::TraitSelf && !concreteType(owner)) return deferred;
            return fail(at, "resolve.type-member", "The type has no member named '" + std::string(interner.text(name.symbol)) + "'.");
        }

        inline std::optional<ID> variant(FileID file, ExprID id, Expected context, const Arguments* args = nullptr, bool requireArguments = true) {
            const auto expected = context.type;
            const auto* entry = use(file, id);
            if (!entry || !entry->name) return {};
            const DeclarationRef* ref = nullptr;
            if (entry->target.kind == "variant") ref = identity(entry);
            else if (
                const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax);
                path
                && path->segment.name
                && entry->target.kind == "type-dependent"
            ) {
                const auto* members = membersOf(pathOwner(file, id, *path));
                if (!members || !members->enumeration) return {};
                const auto found = members->names.find(*entry->name);
                if (found != members->names.end() && found->second.kind == "variant") ref = identityOf(found->second);
            }
            else if (std::holds_alternative<NameExpr>(ast(file).exprs[id.index].syntax) && result.table[expected].declaration) {
                const auto& pattern = result.table[context.pattern];
                if (pattern.form != TypeForm::Nominal || pattern.declaration != result.table[expected].declaration) return {};
                const auto it = index.members.find(*pattern.declaration);
                if (it == index.members.end()) return {};
                const auto member = it->second.names.find(*entry->name);
                if (member == it->second.names.end() || member->second.kind != "variant") return {};
                if (entry->target.status == NameStatus::Error) return error;
                if (entry->target.status != NameStatus::None)
                    return fail(entry->range, "type.ambiguous-variant", "Use the full variant path to distinguish it from the visible binding.");
                ref = std::get_if<DeclarationRef>(&*member->second.identity);
            }
            if (!ref) return {};
            record(file, id).target = *ref;
            const auto& enumeration = std::get<EnumDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
            auto owner = declarationType({ref->file, ref->declaration});
            auto pattern = deferred;
            if (enumeration.parameters) {
                const Site key{ref->file, ref->declaration.index};
                if (!typeParameters.contains(key)) return deferred;
                owner = deferred;
                if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax)) {
                    const auto explicitType = pathOwner(file, id, *path);
                    if (explicitType != deferred) owner = explicitType;
                }
                if (owner == error) return error;
                if (owner == deferred) {
                    const auto& variant = variantItem(*ref);
                    const auto& params = typeParameters.at(key);
                    std::vector<ID> values(params.parameters.size(), deferred);
                    std::vector<ID> patterns(values.size(), deferred);
                    const auto hasContext = result.table[expected].declaration == key && concreteType(expected);
                    if (variant.payload && args && args->items.size() == 1 && args->items.front().value) {
                        const auto arg = *args->items.front().value;
                        const auto kind = argumentKind(file, arg);
                        if (kind == ArgumentKind::Typed || kind == ArgumentKind::GenericCall || (kind == ArgumentKind::Quoted && !hasContext)) {
                            const auto actual = kind == ArgumentKind::GenericCall ?
                                nestedCallType(file, arg, DeductionMode::Independent) :
                                expression(file, arg, fixedType(deferred), false, ExpressionUse::Consuming);
                            if (actual == error) return error;
                            const auto payload = type(ref->file, *variant.payload);
                            const std::vector<bool> locked(values.size());
                            if (params.match(result.table, payload, actual, values, locked) != GenericFunction::Match::Success)
                                return fail(ast(file).exprs[arg.index].source, "type.mismatch", "The payload does not match this variant.");
                            if (current) params.match(result.table, payload, expressionPattern(file, arg), patterns, locked);
                        }
                    }
                    for (std::size_t i = 0; i < values.size(); ++i) {
                        if (values[i] != deferred) continue;
                        if (hasContext) {
                            values[i] = result.table[expected].parts[i];
                            const auto& source = result.table[context.pattern];
                            patterns[i] = source.declaration == key && i < source.parts.size() ? source.parts[i] : inferred;
                            continue;
                        }
                        if (!requireArguments) return deferred;
                        const auto& param = enumeration.parameters->items[i];
                        if (param.defaults.empty()) return fail(entry->range, "type.deduction-missing", "Supply a compile-time argument for '" + std::string(interner.text(param.name->symbol)) + "'.");
                        values[i] = defaultArgument(*enumeration.parameters, params, values, i);
                        if (values[i].index <= inferred.index) return values[i];
                    }
                    auto s = result.table[nominal(*ref, *enumeration.name)];
                    s.parts = std::move(values);
                    owner = result.table.intern(std::move(s));
                    if (current) {
                        auto symbolic = result.table[owner];
                        for (std::size_t i = 0; i < patterns.size(); ++i)
                            if (patterns[i] != deferred) symbolic.parts[i] = patterns[i];
                        pattern = result.table.intern(std::move(symbolic));
                    }
                    instantiationSites.try_emplace(owner, ast(file).exprs[id.index].source);
                    if (!permittedType(owner, entry->range)) return error;
                }
                if (!membersOf(owner) || result.table[owner].declaration != Site{ref->file, ref->declaration.index}) return deferred;
            }
            const auto& item = std::get<Variant>(enumeration.body.variants[ref->declarator]);
            if (pattern == deferred) {
                pattern = owner == expected ? context.pattern : owner;
                if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax))
                    pattern = writtenPattern(file, path->base, owner);
            }
            if (current && pattern != owner) local.expressionPatterns[{file, id.index}] = pattern;
            SemanticType value{TypeForm::ValueArgument, {}, {owner}};
            value.variant = {ref->file, ref->declaration.index, ref->declarator};
            if (item.payload && (args || result.table[specializeType(owner, type(ref->file, *item.payload))].name != "void")) {
                if (!args || args->items.size() != 1 || !args->items[0].value || args->items[0].name || args->items[0].useDefault)
                    return fail(entry->range, "type.variant-payload", "Supply one positional payload for this variant.");
                const auto declared = type(ref->file, *item.payload);
                const auto payload = specializeType(owner, declared);
                const auto expr = *args->items[0].value;
                if (expression(file, expr, {payload, specializeType(pattern, declared)}, false, ExpressionUse::Consuming) == error) return error;
                const auto known = knownValue(file, expr, payload);
                if (known == deferred) return owner;
                value.elements.append(known);
            }
            else if (args) return fail(entry->range, "type.variant-payload", "Write a payload-free variant without parentheses.");
            const auto* members = membersOf(owner);
            if (members && members->destructors.empty())
                record(file, id).constantValue = result.table.intern(std::move(value));
            return owner;
        }

        inline LiteralEvaluator literals(FileID file) { return {ast(file), interner, result, current, literalSubtrees.at(file)}; }

        inline bool integerType(ID id) const {
            const auto& shape = result.table[id];
            return shape.form == TypeForm::Primitive && TypeTable::width(shape.name) && !shape.name.starts_with('f');
        }

        inline ID rangeType(FileID file, const RangeExpr& range, ID bound) {
            const auto form = range.inclusive ? TypeForm::InclusiveRange : TypeForm::Range;
            auto constants = literals(file);
            if (bound == deferred && range.first && range.last && constants.matches(*range.first) && constants.matches(*range.last))
                return result.table.wrap(form, constants.commonBounds(*range.first, *range.last));
            const bool inferFirst = bound == deferred && range.first && constants.matches(*range.first) && range.last;
            ID first = deferred, last = deferred;
            if (range.first && !inferFirst) first = expression(file, *range.first, fixedType(bound));
            if (range.last) last = expression(file, *range.last, fixedType(bound == deferred && integerType(first) && constants.matches(*range.last) ? first : bound));
            if (inferFirst) first = expression(file, *range.first, fixedType(last));
            if (first == error || last == error) return error;
            if ((range.first && first == deferred) || (range.last && last == deferred)) return deferred;
            for (auto item : {range.first, range.last}) {
                if (item && !integerType(record(file, *item).type))
                    return fail(ast(file).exprs[item->index].source, "type.range-bounds", "A range bound must have an integer type.");
            }
            if (bound != deferred) return result.table.wrap(form, bound);
            if (!range.first) return result.table.wrap(form, last);
            if (!range.last) return result.table.wrap(form, first);
            if (result.table.accepts(first, last, false)) {
                finish(file, *range.last, last, first, false);
                return result.table.wrap(form, first);
            }
            if (result.table.accepts(last, first, false)) {
                finish(file, *range.first, first, last, false);
                return result.table.wrap(form, last);
            }
            return fail(ast(file).exprs[range.last->index].source, "type.range-bounds", "The range bounds have no common integer type.");
        }

        inline const NameIndex::TypeMembers* membersOf(ID id) const {
            const auto& shape = result.table[id];
            if (!shape.declaration || shape.form != TypeForm::Nominal) return nullptr;
            const auto it = index.members.find(*shape.declaration);
            return it == index.members.end() ? nullptr : &it->second;
        }

        inline bool memberVisible(const NameIndex::TypeMembers& members, Symbol name, SourceRange at) const {
            if (members.fieldVisible(name, at, interner)) return true;
            if (members.blocks.empty()) return false;
            const auto type = members.blocks.front();
            const auto bodies = implementationBodies.find({type.file, type.declaration.index});
            return bodies != implementationBodies.end()
                && std::ranges::any_of(
                    bodies->second,
                    [&](SourceRange body) {
                        return body.file == at.file && body.begin <= at.begin && at.end <= body.end;
                    }
                );
        }

        inline bool mayHaveTraitMembers(ID owner) {
            const auto* members = membersOf(owner);
            if (members) {
                // The declaration of a parametric enum is open, but the payloads
                // of a concrete instance with a complete body are known.
                if (!members->complete && !(members->enumeration && members->completeBody && concreteType(owner))) return true;
                for (auto ref : members->blocks) {
                    const auto& decl = ast(ref.file).decls[ref.declaration.index].syntax;
                    const auto* type = std::get_if<TypeDecl>(&decl);
                    const auto& body = type ? type->body.members : std::get<EnumDecl>(decl).body.members;
                    for (auto child : body) {
                        if (const auto* wrapper = std::get_if<MemberDecl>(&ast(ref.file).decls[child.index].syntax)) child = wrapper->declaration;
                        if (std::holds_alternative<TraitImplementationDecl>(ast(ref.file).decls[child.index].syntax)) return true;
                    }
                }
            }
            for (const auto& module : index.graph.modules) for (auto ref : module.implementations) {
                const auto& impl = std::get<TraitImplementationDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                if (impl.target && type(ref.file, *impl.target) == owner) return true;
            }
            return false;
        }

        inline ID traitAlias(ID target) {
            const auto form = result.table[target].form;
            if (form == TypeForm::Trait || form == TypeForm::TraitCombination || target.index <= inferred.index) return target;
            // An alias of one type still denotes a constraint, not a comptime value parameter.
            return result.table.wrap(TypeForm::TraitCombination, target);
        }

        inline bool collectGenericImplementation(DeclarationRef ref, TypeID target) {
            const auto* declaration = identity(use(ref.file, target));
            if (!declaration) return false;
            const Site site{declaration->file, declaration->declaration.index};
            const auto pattern = typeParameters.find(site);
            if (pattern == typeParameters.end()) return false;
            const auto& syntax = ast(ref.file).types[target.index].syntax;
            const auto* named = std::get_if<NamedType>(&syntax);
            const auto* path = std::get_if<PathType>(&syntax);
            const auto* args = named && named->arguments ? &*named->arguments : path && path->segment.arguments ? &*path->segment.arguments : nullptr;
            if (!args || args->items.size() != pattern->second.parameters.size()) return false;
            if (!std::ranges::all_of(args->items, [](const auto& arg) { return std::holds_alternative<ComptimeParameter>(arg); })) return false;
            for (std::size_t i = 0; i < args->items.size(); ++i) {
                const auto& param = std::get<ComptimeParameter>(args->items[i]);
                if (param.name) global.bindings.emplace(Site{ref.file, param.name->at.source.begin}, pattern->second.parameters[i]);
            }
            genericImplementations[site].push_back(ref);
            implementationBodies[site].push_back(std::get<TraitImplementationDecl>(syntaxOf(ref)).body.at.source);
            return true;
        }

        inline bool implementationEnabled(DeclarationRef ref, ID owner) {
            const auto& impl = std::get<TraitImplementationDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
            if (!impl.condition) return true;
            const auto answer = evaluateCondition(ref, impl.condition->expression, owner, {}, {});
            markBranch(impl.body.at.source, answer.value_or(false));
            if (!answer) {
                const auto at = impl.condition->at.source;
                if (conditionErrors.emplace(at.file, at.begin, at.file, at.begin).second)
                    fail(at, "type.declaration-condition", "A trait implementation condition must be known at compile time.");
            }
            return answer.value_or(false);
        }

        inline const DeclSyntax& syntaxOf(DeclarationRef ref) const {
            return ast(ref.file).decls[ref.declaration.index].syntax;
        }

        inline DeclarationRef declarationOf(ID id) const {
            const auto [file, index] = *result.table[id].declaration;
            return {file, DeclID{index}};
        }

        inline void checkTraitNames(FileID file, const DeclarationBody& body) {
            SymbolTable<SourceRange> seen;
            for (auto id : body.members) {
                if (const auto* wrapper = std::get_if<MemberDecl>(&ast(file).decls[id.index].syntax)) id = wrapper->declaration;
                const auto& decl = ast(file).decls[id.index].syntax;
                const auto* fn = std::get_if<FunctionDecl>(&decl);
                const auto* field = std::get_if<FieldRequirementDecl>(&decl);
                if (!fn && !field) continue;
                const auto& name = fn ? fn->name : field->name;
                if (!name) continue;
                const auto [it, added] = seen.emplace(name->symbol, name->at.source);
                if (!added) result.diagnostics.push_back({"type.duplicate-member", "This member has already been declared.", name->at.source, it->second});
            }
        }

        inline void collectTraits() {
            for (const auto& [file, input] : index.files) {
                for (std::size_t i = 0; i < input->ast.decls.size(); ++i) {
                    const auto& syntax = input->ast.decls[i].syntax;
                    const Site site{file, i};
                    if (const auto* trait = std::get_if<TraitDecl>(&syntax)) {
                        checkTraitNames(file, trait->body);
                        auto& members = traits[site];
                        members.enumeration = true; // Like an enum, a trait has public members by default.
                        members.typeBodies.push_back(trait->body.at.source);
                        NameIndex::addMembers(members, input->ast, trait->body.members);
                        if (trait->parameters) collectParameters(site, *trait->parameters, traitParameters);
                    }
                    else if (const auto* impl = std::get_if<TraitImplementationDecl>(&syntax)) {
                        checkTraitNames(file, impl->body);
                        const auto check = [&](const auto& fn) {
                            const auto reject = [&](const auto& parameter) {
                                if (!parameter.defaults.empty())
                                    fail(parameter.at.source, "type.trait-default", "Declare parameter defaults on the trait, not on its implementation.");
                            };
                            if (fn.comptimeParameters) for (const auto& p : fn.comptimeParameters->items) reject(p);
                            for (const auto& p : fn.parameters.items) reject(p);
                        };
                        for (auto id : impl->body.members) {
                            if (const auto* wrapper = std::get_if<MemberDecl>(&input->ast.decls[id.index].syntax)) id = wrapper->declaration;
                            const auto& member = input->ast.decls[id.index].syntax;
                            if (const auto* fn = std::get_if<FunctionDecl>(&member)) check(*fn);
                            if (const auto* op = std::get_if<OperatorDecl>(&member)) check(*op);
                        }
                    }
                    else if (const auto* alias = std::get_if<AliasDecl>(&syntax); alias && alias->trait && alias->parameters)
                        collectParameters(site, *alias->parameters, traitParameters);
                }
            }
        }

        inline ID traitApplication(FileID file, DeclarationRef ref, const ComptimeArgumentList& args) {
            const Site site{ref.file, ref.declaration.index};
            const auto& node = syntaxOf(ref);
            const auto* trait = std::get_if<TraitDecl>(&node);
            const auto* alias = std::get_if<AliasDecl>(&node);
            const auto& params = trait ? trait->parameters : alias->parameters;
            if (!params) return fail(args.at.source, "type.argument-count", "This trait has no compile-time parameters.");
            collectParameters(site, *params, traitParameters);
            const auto pattern = traitParameters.find(site);
            if (pattern == traitParameters.end()) return deferred;
            std::vector<ID> values(params->items.size(), deferred);
            std::vector<bool> supplied(values.size());
            if (auto issue = explicitArguments(file, args, *params, pattern->second, values, supplied)) return *issue;
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (values[i] == deferred && !params->items[i].defaults.empty()) values[i] = defaultArgument(*params, pattern->second, values, i);
                if (values[i] == deferred) return fail(args.at.source, "type.deduction-missing", "A trait argument is missing.");
            }
            const auto id = trait && trait->name ?
                result.table.intern({TypeForm::Trait, std::string(interner.text(trait->name->symbol)), values, {}, site})
                : deferred;
            if (collectingImplementations) pendingRequirements.push_back({&*params, values, args.at.source, id});
            else if (!requirements(*params, values, args.at.source)) return error;
            if (alias) {
                if (!activeTraitAliases.insert(site).second)
                    return fail(args.at.source, "type.declaration-cycle", "This trait alias depends on itself.");
                const auto target = type(ref.file, alias->target);
                activeTraitAliases.erase(site);
                return traitAlias(substitute(pattern->second, target, values));
            }
            return id == deferred ? error : id;
        }

        inline ID traitOperand(FileID file, TypeOrExpr operand) {
            if (const auto* value = std::get_if<ExprID>(&operand)) {
                const auto& syntax = ast(file).exprs[value->index].syntax;
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) return traitOperand(file, group->expression);
                if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                    const auto op = interner.text(binary->operation);
                    if (op == "|" || op == "&")
                        return combination(op, traitOperand(file, binary->left), traitOperand(file, binary->right));
                }
            }
            return typeArgument(file, operand);
        }

        inline ID combination(std::string_view op, ID left, ID right) {
            if (left == error || right == error) return error;
            if (left == deferred || right == deferred) return deferred;
            return result.table.intern({TypeForm::TraitCombination, std::string(op), {left, right}});
        }

        inline bool satisfies(ID owner, ID constraint) {
            const auto& shape = result.table[constraint];
            if (shape.form == TypeForm::TraitCombination) {
                if (shape.parts.size() == 1) return owner == shape.parts.front();
                const auto a = satisfies(owner, shape.parts[0]);
                return shape.name == "|" ? a || satisfies(owner, shape.parts[1]) : a && satisfies(owner, shape.parts[1]);
            }
            if (shape.form == TypeForm::Function) {
                const auto& actual = result.table[owner];
                return (actual.form == TypeForm::Closure || actual.form == TypeForm::Function)
                    && actual.parts == shape.parts
                    && actual.transfers == shape.transfers;
            }
            if (shape.form != TypeForm::Trait) return constraint == owner;
            if (result.table[owner].form == TypeForm::TraitSelf) return result.table[owner].parts.front() == constraint;
            return implementation(owner, constraint) != nullptr;
        }

        // A binary operator may still have a viable form on the other side.
        // Keep the first failed parameter until selection finishes. Only a
        // reported constraint should enter the diagnostic deduplication set.
        struct ArgumentFailure {
            const ComptimeParameter* parameter = nullptr;
            ID argument = deferred;
        };

        inline ID argumentFailure(SourceRange at, ArgumentFailure failure, ArgumentFailure* pending = nullptr) {
            if (pending) {
                if (!pending->parameter) *pending = failure;
                return deferred;
            }
            const auto& param = *failure.parameter;
            const auto name = std::string(interner.text(param.name->symbol));
            if (failure.argument == deferred)
                return fail(at, "type.deduction-missing", "Supply a compile-time argument for '" + name + "'.");
            if (conditionErrors.emplace(at.file, at.begin, param.at.source.file, param.at.source.begin).second)
                fail(at, "type.constraint", result.table.spelling(failure.argument) + " does not meet the requirement of '" + name + "'.");
            return error;
        }

        inline bool requirements(
            const ComptimeParameterList& params,
            const std::vector<ID>& args,
            SourceRange at,
            std::optional<ID> owner = {},
            std::optional<ID> enclosingTrait = {},
            ArgumentFailure* pending = nullptr
        ) {
            if (params.items.size() > args.size()) return true;
            const auto offset = args.size() - params.items.size();
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto arg = runtimeType(args[offset + i]);
                const auto& param = params.items[i];
                // Only the implementation can answer constraints about self.
                // Member lookup inside the body still sees the declaring trait.
                if (!concreteType(arg) || result.table[arg].form == TypeForm::TraitSelf || !param.name) continue;
                const auto kind = result.table[arg].form;
                const bool trait = kind == TypeForm::Trait || kind == TypeForm::TraitCombination;
                if (param.category) {
                    const auto name = interner.text(*param.category);
                    const auto* members = membersOf(arg);
                    if ((name == "trait") == trait && (name != "enum" || (members && members->enumeration))) continue;
                }
                else if (param.constraint) {
                    auto constraint = type(param.at.source.file, *param.constraint);
                    if (kind == TypeForm::ValueArgument) continue;
                    GenericFunction pattern;
                    std::vector<ID> values;
                    for (std::size_t j = 0; j < i; ++j) {
                        if (!params.items[j].name) continue;
                        const auto source = params.items[j].name->at.source;
                        if (auto binding = global.bindings.find({source.file, source.begin}); binding != global.bindings.end()) {
                            pattern.parameters.push_back(binding->second);
                            values.push_back(args[offset + j]);
                        }
                    }
                    constraint = runtimeType(specializeMember(substitute(pattern, constraint, values), owner, enclosingTrait));
                    if (!concreteType(constraint) || satisfies(arg, constraint)) continue;
                }
                else continue;
                argumentFailure(at, {&param, arg}, pending);
                return false;
            }
            return true;
        }

        inline ID traitQuery(FileID file, ExprID id, const TraitQueryExpr& query, ExpressionUse context) {
            auto constraint = traitOperand(file, query.trait);
            auto& info = record(file, id);
            ID owner = deferred;
            if (const auto* expr = std::get_if<ExprID>(&query.subject); expr && !namesType(file, *expr)) {
                owner = expression(file, *expr, fixedType(deferred), false, context == ExpressionUse::Projection ? context : ExpressionUse::Value);
                info.traitReceiver = *expr;
            }
            else owner = typeArgument(file, query.subject);
            if (owner == error || constraint == error) return error;
            if (!concreteType(constraint) || !concreteType(owner)) return deferred;
            const auto isTrait = [&](ID value) {
                const auto form = result.table[value].form;
                return form == TypeForm::Trait || form == TypeForm::TraitCombination;
            };
            if (isTrait(owner) && !isTrait(constraint)) std::swap(owner, constraint);
            // Queries inspect the implementing type, but the receiver and the
            // method signature keep the abstract self type of the default body.
            if (!validatingDefault() || result.table[owner].form != TypeForm::TraitSelf)
                info.constantBits = satisfies(runtimeType(owner), runtimeType(constraint));
            if (result.table[constraint].form != TypeForm::Trait) return result.table.primitive("bool");
            return result.table.intern({TypeForm::TraitImplementation, "trait implementation", {owner, constraint}, {}, result.table[constraint].declaration});
        }

        inline void indexImplementation(DeclarationRef ref, ID owner, bool specialized = false) {
            if (!concreteType(owner)) return;
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            if (impl.trait.empty() || !impl.trait.back().name) return;
            const auto& segment = impl.trait.back();
            const auto at = segment.name->at.source;
            const auto& uses = names.at(ref.file).uses;
            const auto name = std::ranges::find_if(uses, [&](const NameUse& u) { return u.range.begin == at.begin && identityOf(u.target); });
            if (name == uses.end()) return;
            const auto target = *identityOf(name->target);
            const auto& node = syntaxOf(target);
            if (!std::holds_alternative<TraitDecl>(node) && !std::holds_alternative<AliasDecl>(node)) {
                fail(at, "type.trait", "An implementation must name a trait.");
                return;
            }
            auto identity = segment.arguments ? traitApplication(ref.file, target, *segment.arguments) : declarationType(target);
            if (specialized) identity = specializeType(owner, identity);
            if (result.table[identity].form != TypeForm::Trait) {
                if (identity != error) fail(at, "type.trait", "An implementation needs one concrete trait.");
                return;
            }
            const auto trait = declarationOf(identity);
            const auto module = index.graph.files.at(ref.file).module;
            const auto& type = result.table[owner];
            if (
                !impl.inlineImplementation
                && module != index.graph.files.at(trait.file).module
                && (!type.declaration || module != index.graph.files.at(type.declaration->first).module)
            )
                fail(at, "type.trait-module", "An implementation belongs in the module of the trait or of the type.");
            auto& entry = implementations[owner].emplace_back(ImplementedTrait{trait, identity, ref, at});
            const auto& members = traits.at(*result.table[identity].declaration);
            for (auto op : members.operators)
                if (operatorDecl(op).body) entry.defaults.push_back(op);
            NameIndex::TypeMembers definitions;
            NameIndex::addMembers(definitions, ast(ref.file), impl.body.members);
            entry.operators = std::move(definitions.operators);
            for (const auto& [symbol, member] : definitions.names)
                if (member.kind == "method") entry.methods.emplace(symbol, *identityOf(member));
            if (!specialized) {
                if (!impl.inlineImplementation && type.form == TypeForm::Nominal && type.declaration)
                    implementationBodies[*type.declaration].push_back(impl.body.at.source);
                implementationOwners.emplace(Site{ref.file, ref.declaration.index}, owner);
                for (auto op : entry.operators) implementationOwners.emplace(Site{op.file, op.declaration.index}, owner);
            }
        }

        inline void addForwarding(ID owner, FileID file, TypeID syntax, ID trait) {
            const auto& shape = result.table[trait];
            if (shape.form == TypeForm::TraitCombination && shape.name == "&") {
                for (auto part : shape.parts) addForwarding(owner, file, syntax, part);
                return;
            }
            const auto at = ast(file).types[syntax.index].source;
            if (shape.form != TypeForm::Trait) {
                if (trait != error && trait != deferred) fail(at, "type.trait-forward", "An enum can forward only concrete traits joined with '&'.");
                return;
            }
            auto& entry = implementations[owner].emplace_back(ImplementedTrait{declarationOf(trait), trait, {}, at});
            entry.forwarded = true;
            entry.operators = traits.at(*shape.declaration).operators;
        }

        inline const std::vector<ImplementedTrait>* implementationsFor(ID owner) {
            const auto* members = membersOf(owner);
            if (members && concreteType(owner) && indexedSpecializations.insert(owner).second) {
                if (!result.table[owner].parts.empty()) {
                    for (auto impl : members->implementations) indexImplementation(impl, owner, true);
                    if (auto found = genericImplementations.find(*result.table[owner].declaration); found != genericImplementations.end())
                        for (auto impl : found->second) indexImplementation(impl, owner, true);
                }
                if (members->enumeration && !members->blocks.empty()) {
                    const auto ref = members->blocks.front();
                    const auto& en = std::get<EnumDecl>(syntaxOf(ref));
                    if (en.trait) addForwarding(owner, ref.file, *en.trait, specializeType(owner, type(ref.file, *en.trait)));
                }
            }
            const auto it = implementations.find(owner);
            return it == implementations.end() ? nullptr : &it->second;
        }

        inline const ImplementedTrait* implementation(ID owner, ID trait) {
            if (const auto* entries = implementationsFor(owner))
                for (const auto& item : *entries)
                    if (item.identity == trait && (item.forwarded || implementationEnabled(item.implementation, owner))) return &item;
            return nullptr;
        }

        inline ID traitSignature(DeclarationRef ref, ID owner, std::optional<ID> trait, const std::vector<ID>& arguments = {}, TypedExpression* call = nullptr) {
            const auto& syntax = syntaxOf(ref);
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            const auto* op = std::get_if<OperatorDecl>(&syntax);
            const auto returns = fn ? std::optional{fn->result} : op->result ? op->result : op->operation.conversion;
            if (!returns) return deferred;
            const auto& params = fn ? fn->comptimeParameters : op->comptimeParameters;
            FunctionInstance frame{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, {}, {}, {}};
            frame.owner = owner;
            frame.trait = trait;
            auto* caller = std::exchange(current, &frame);
            auto scope = std::exchange(local, {});
            if (params) for (std::size_t i = 0; i < params->items.size() && i < arguments.size(); ++i)
                    bind(params->items[i].name, fixedType(arguments[i]));
            auto sig = signature(ref.file, *returns, fn ? fn->parameters : op->parameters, TypeForm::Closure, owner);
            if (fn && call && sig.index > inferred.index) {
                call->traitDefaults.clear();
                const auto& parts = result.table[sig].parts;
                for (std::size_t i = 0; i < fn->parameters.items.size(); ++i) {
                    const auto& p = fn->parameters.items[i];
                    if (p.defaults.empty()) continue;
                    const auto actual = parts[i + 1];
                    const auto value = checkDefault(ref.file, p.defaults.front(), {actual, p.type ? writtenPattern(ref.file, *p.type, actual) : ownerPattern(owner)});
                    if (value == error) sig = error;
                    else if (value.index > inferred.index) call->traitDefaults.emplace_back(i, value);
                }
            }
            current = caller;
            local = std::move(scope);
            return sig;
        }

        inline ID requirementType(DeclarationRef field, ID owner, ID trait) {
            FunctionInstance frame{ast(field.file).decls[field.declaration.index].source, field.declaration, {}, {}, {}};
            frame.owner = owner;
            frame.trait = trait;
            auto* caller = std::exchange(current, &frame);
            auto scope = std::exchange(local, {});
            const auto id = type(field.file, std::get<FieldRequirementDecl>(syntaxOf(field)).type);
            current = caller;
            local = std::move(scope);
            return id;
        }

        inline bool mentionsSelf(DeclarationRef ref) const {
            const auto& syntax = syntaxOf(ref);
            const auto containsSelf = [&](TypeID type) {
                const auto& tree = ast(ref.file);
                const auto at = tree.types[type.index].source;
                return std::ranges::any_of(
                    tree.exprs,
                    [&](const auto& n) {
                        const auto* token = std::get_if<LiteralExpr>(&n.syntax);
                        return token && at.begin <= n.source.begin && n.source.end <= at.end && interner.text(token->spelling) == "self";
                    }
                );
            };
            if (const auto* field = std::get_if<FieldRequirementDecl>(&syntax)) return containsSelf(field->type);
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            const auto* op = std::get_if<OperatorDecl>(&syntax);
            const auto returns = fn ? std::optional{fn->result} : op->result ? op->result : op->operation.conversion;
            const auto& params = fn ? fn->parameters : op->parameters;
            return (returns && containsSelf(*returns))
                || std::ranges::any_of(
                    params.items,
                    [&](const Parameter& p) {
                        return p.type && containsSelf(*p.type);
                    }
                );
        }

        // Self has the trait's capabilities even when its representation is already known.
        inline ID traitSelf(ID trait) {
            return result.table.intern({TypeForm::TraitSelf, "type(self)", {trait}});
        }

        inline bool validatingDefault() const {
            return current && current->defaultMethod && result.table[*current->owner].form == TypeForm::TraitSelf;
        }

        inline ID runtimeType(ID type) {
            if (!current || !current->defaultMethod || validatingDefault()) return type;
            return substitute(GenericFunction{{}, {traitSelf(*current->trait)}}, type, {*current->owner});
        }

        inline void defaultBody(DeclarationRef method, const std::vector<ID>& arguments) {
            const auto trait = *current->trait;
            const auto sig = traitSignature(method, traitSelf(trait), trait, arguments);
            if (sig.index <= inferred.index) return;
            const auto& params = methodParameters(method);
            if (params)
                for (std::size_t i = 0; i < params->items.size() && i < arguments.size(); ++i) bind(params->items[i].name, fixedType(arguments[i]));
            const auto& parts = result.table[sig].parts;
            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(method))) callableBody(method.file, *fn, parts);
            else callableBody(method.file, operatorDecl(method), parts);
        }

        inline void validateDefaults() {
            for (const auto& [site, members] : traits) {
                const DeclarationRef ref{site.first, DeclID{site.second}};
                auto trait = declarationType(ref);
                if (trait == deferred) {
                    const auto pattern = traitParameters.find(site);
                    const auto& decl = std::get<TraitDecl>(syntaxOf(ref));
                    if (pattern == traitParameters.end() || !decl.name) continue;
                    // Member types can depend on unknown type arguments. Value
                    // parameters retain their declared type for default arguments.
                    auto arguments = pattern->second.parameters;
                    for (auto& arg : arguments) if (result.table[arg].form == TypeForm::Parameter) arg = deferred;
                    trait = result.table.intern({TypeForm::Trait, std::string(interner.text(decl.name->symbol)), std::move(arguments), {}, site});
                }
                const auto check = [&](DeclarationRef method) {
                    const auto at = ast(method.file).decls[method.declaration.index].source;
                    if (dependsOnParameter(at)) return;
                    FunctionInstance frame{at, method.declaration, {}, {}, {}};
                    frame.owner = traitSelf(trait);
                    frame.trait = trait;
                    frame.defaultMethod = true;
                    current = &frame;
                    defaultBody(method, {});
                    current = nullptr;
                    local = {};
                };
                for (const auto& [name, member] : members.names)
                    if (member.kind == "method") check(*identityOf(member));
                for (auto op : members.operators) if (operatorDecl(op).body) check(op);
            }
        }

        // Materialize the already checked body for MIR. Member choices are never
        // looked up on the concrete type, including for indirect uses of self.
        inline void specializeDefault(FunctionInstance& instance) {
            const auto& ops = traits.at(*result.table[*instance.trait].declaration).operators;
            const auto* impl = implementation(*instance.owner, *instance.trait);
            for (auto& binding : instance.declarations) binding.type = runtimeType(binding.type);
            for (auto& [id, stmt] : instance.statements) {
                stmt.type = runtimeType(stmt.type);
                if (stmt.iterator) stmt.iterator = runtimeType(*stmt.iterator);
            }
            for (auto& [id, expr] : instance.expressions) {
                expr.type = runtimeType(expr.type);
                expr.expected = runtimeType(expr.expected);
                if (expr.layoutType) expr.layoutType = runtimeType(*expr.layoutType);
                if (expr.traitOwner) expr.traitOwner = runtimeType(*expr.traitOwner);
                if (expr.trait) expr.trait = runtimeType(*expr.trait);
                if (expr.pathOwner) expr.pathOwner = runtimeType(*expr.pathOwner);
                if (expr.constantValue) expr.constantValue = runtimeType(*expr.constantValue);
                for (auto& part : expr.conversions) part.target = runtimeType(part.target);
                for (auto& pattern : expr.patterns) pattern.payload = runtimeType(pattern.payload);
                const auto bindOperator = [&](std::optional<DeclarationRef>& op, std::optional<std::size_t>& selected) {
                    if (!impl || !op || selected || !std::ranges::any_of(ops, [&](auto candidate) { return candidate == *op; })) return;
                    const auto target = traitMethod(*instance.owner, *impl, *op, ast(instance.source.file).exprs[id].source);
                    if (!target) return;
                    op = target->declaration;
                    // Different instantiations of one trait may share an operator declaration and owner.
                    selected = target->instance;
                };
                bindOperator(expr.target, expr.instance);
                bindOperator(expr.equalityOperator, expr.equalityInstance);
            }
        }

        inline std::optional<TraitTarget> traitMethod(
            ID owner,
            const ImplementedTrait& impl,
            DeclarationRef requirement,
            SourceRange at,
            const std::vector<ID>& args = {}
        ) {
            if (rejectedTypes.contains(impl.identity) || rejectedTypes.contains(owner)) return {};
            const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(requirement));
            auto ref = requirement;
            if (fn) {
                if (!fn->name) return {};
                const auto found = impl.methods.find(fn->name->symbol);
                if (found != impl.methods.end()) ref = found->second;
                else if (!fn->body && !impl.forwarded) return {};
            }
            else if (!impl.forwarded) {
                const auto& op = operatorDecl(requirement);
                const auto name = op.operation.spelling ? interner.text(*op.operation.spelling) : std::string_view{};
                const auto receiver = !op.parameters.items.empty() && op.parameters.items.front().receiver ? 0u : 1u;
                const auto conversion = op.operation.conversion ? conversionTarget(requirement, owner, impl.identity) : deferred;
                const auto found = findOperator(impl.operators, name, op.parameters.items.size(), receiver, conversion, owner, impl.identity);
                if (found) ref = *found;
                else if (!op.body) return {};
            }
            const auto& params = methodParameters(ref);
            if ((params ? params->items.size() : 0) != args.size()) return {};
            const auto sig = traitSignature(ref, owner, impl.identity, args);
            if (sig.index <= inferred.index) return {};
            std::vector<ID> key{owner, impl.identity};
            key.insert(key.end(), args.begin(), args.end());
            auto id = functionInstance(at, ref, key, sig, owner);
            if (!id) return {};
            auto& instance = result.instances[*id];
            instance.trait = impl.identity;
            instance.defaultMethod = ref == requirement;
            if (impl.forwarded && !result.forwarding.contains(*id)) {
                auto& targets = result.forwarding[*id];
                for (auto block : membersOf(owner)->blocks) {
                    const auto& en = std::get<EnumDecl>(syntaxOf(block));
                    for (const auto& item : en.body.variants) {
                        const auto* variant = std::get_if<Variant>(&item);
                        if (!variant || !variant->name) continue;
                        auto& target = targets.emplace_back();
                        if (!variant->payload) continue;
                        const auto payload = specializeType(owner, type(block.file, *variant->payload));
                        if (const auto* implementation = this->implementation(payload, impl.identity))
                            target = traitMethod(payload, *implementation, requirement, at, args);
                    }
                }
            }
            return TraitTarget{ref, *id};
        }

        inline const std::optional<ComptimeParameterList>& methodParameters(DeclarationRef ref) const {
            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(ref))) return fn->comptimeParameters;
            return operatorDecl(ref).comptimeParameters;
        }

        inline std::optional<GenericFunction> methodPattern(DeclarationRef ref) {
            const auto& params = methodParameters(ref);
            if (!params) return GenericFunction{};
            return parameterPattern({ref.file, ref.declaration.index}, *params);
        }

        inline bool matchingSignature(DeclarationRef requirement, DeclarationRef definition, ID owner, ID trait) {
            const auto& declared = methodParameters(requirement);
            const auto& supplied = methodParameters(definition);
            if (declared.has_value() != supplied.has_value()) return false;
            if (declared && declared->items.size() != supplied->items.size()) return false;
            const auto expected = methodPattern(requirement);
            const auto actual = methodPattern(definition);
            if (!expected || !actual) return true; // Parameter packs are checked when pack expansion is available.
            if (declared) for (std::size_t i = 0; i < declared->items.size(); ++i) {
                const auto& a = declared->items[i];
                const auto& b = supplied->items[i];
                if (a.category != b.category || a.constraint.has_value() != b.constraint.has_value() || a.pack != b.pack) return false;
                if (!a.constraint) continue;
                auto want = type(requirement.file, *a.constraint);
                const auto& shape = result.table[trait];
                if (!shape.parts.empty()) want = substitute(traitParameters.at(*shape.declaration), want, shape.parts);
                const auto got = specializeType(owner, type(definition.file, *b.constraint));
                // Compare dependent constraints after renaming the method parameters by position.
                if (want != substitute(*actual, got, expected->parameters)) return false;
            }
            return traitSignature(requirement, owner, trait, expected->parameters) == traitSignature(definition, owner, trait, expected->parameters);
        }

        inline void validateImplementations(ID owner) {
            const auto* entries = implementationsFor(owner);
            if (!entries) return;
            const auto* concrete = membersOf(owner);
            std::set<ID> seen;
            for (const auto& impl : *entries) {
                if (!impl.forwarded && !implementationEnabled(impl.implementation, owner)) continue;
                if (rejectedTypes.contains(owner) || !permittedComponents(impl.identity, impl.at)) continue;
                // Aliases and generic owners may have substituted previously
                // unknown arguments since the implementation was indexed.
                const auto& params = std::get<TraitDecl>(syntaxOf(impl.trait)).parameters;
                if (params && !requirements(*params, result.table[impl.identity].parts, impl.at)) continue;
                if (!seen.insert(impl.identity).second) {
                    const auto at = impl.forwarded ? std::ranges::find(*entries, impl.identity, &ImplementedTrait::identity)->at : impl.at;
                    fail(at, "type.duplicate-implementation", "This type already implements " + result.table.spelling(impl.identity) + ".");
                    continue;
                }
                const auto& members = traits.at(*result.table[impl.identity].declaration);
                for (auto field : members.fields) {
                    const auto& requirement = std::get<FieldRequirementDecl>(syntaxOf(field));
                    if (!requirement.name) continue;
                    const auto name = requirement.name->symbol;
                    const auto wanted = requirementType(field, owner, impl.identity);
                    if (concrete && !concrete->enumeration) {
                        const auto it = concrete->names.find(name);
                        if (
                            it != concrete->names.end()
                            && it->second.kind == "field"
                            && specializeType(owner, declarationType(*identityOf(it->second))) == wanted
                        ) continue;
                    }
                    fail(
                        impl.at,
                        "type.trait-field",
                        "Expected the field '" + std::string(interner.text(name)) + "' with exact type " + result.table.spelling(wanted) + "."
                    );
                }
                if (impl.forwarded) {
                    for (auto ref : concrete->blocks) for (const auto& item : std::get<EnumDecl>(syntaxOf(ref)).body.variants) {
                        const auto* v = std::get_if<Variant>(&item);
                        if (!v || !v->name) continue;
                        if (v->payload) {
                            const auto payload = specializeType(owner, type(ref.file, *v->payload));
                            if (!satisfies(payload, impl.identity))
                                fail(v->name->at.source, "type.trait-payload", "The payload does not implement " + result.table.spelling(impl.identity) + ".");
                        }
                        else {
                            const auto nonVoid = [&](DeclarationRef method) {
                                const auto pattern = methodPattern(method);
                                if (!pattern) return false;
                                const auto sig = traitSignature(method, owner, impl.identity, pattern->parameters);
                                return sig.index > inferred.index && result.table[result.table[sig].parts.front()].name != "void";
                            };
                            if (
                                std::ranges::any_of(members.operators, nonVoid)
                                || std::ranges::any_of(
                                    members.names,
                                    [&](const auto& m) {
                                        return m.second.kind == "method" && nonVoid(*identityOf(m.second));
                                    }
                                )
                            ) fail(v->name->at.source, "type.trait-payload", "A variant without a payload cannot supply a non-void result.");
                        }
                    }
                    for (auto op : members.operators)
                        if (mentionsSelf(op)) fail(impl.at, "type.trait-forward", "Cannot forward an operator that uses type(self) outside its receiver.");
                }
                for (const auto& [name, method] : impl.methods) {
                    const auto declared = members.names.find(name);
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(method));
                    if (declared == members.names.end() || declared->second.kind != "method")
                        fail(fn.name->at.source, "type.trait-member", "The trait does not declare this method.");
                }
                for (const auto& [name, member] : members.names) {
                    if (member.kind != "method") continue;
                    const auto requirement = *identityOf(member);
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(requirement));
                    const auto word = std::string(interner.text(name));
                    const auto def = impl.methods.find(name);
                    if (impl.forwarded) {
                        if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver || mentionsSelf(requirement))
                            fail(impl.at, "type.trait-forward", "Cannot forward '" + word + "'. It needs a receiver and cannot use type(self) elsewhere.");
                        continue;
                    }
                    if (def == impl.methods.end() && !fn.body) {
                        fail(impl.at, "type.trait-required", "The required method '" + word + "' is missing.");
                        continue;
                    }
                    if (def != impl.methods.end()) {
                        const auto& supplied = std::get<FunctionDecl>(syntaxOf(def->second));
                        if (
                            !matchingSignature(requirement, def->second, owner, impl.identity)
                            || (
                                !fn.parameters.items.empty()
                                && !supplied.parameters.items.empty()
                                && fn.parameters.items.front().receiver != supplied.parameters.items.front().receiver
                            )
                        ) {
                            fail(supplied.name->at.source, "type.trait-signature", "The method signature does not match the trait.");
                            continue;
                        }
                    }
                    if (!fn.comptimeParameters) traitMethod(owner, impl, requirement, impl.at);
                }
                if (!impl.forwarded) validateTraitOperators(owner, impl, members);
            }
        }

        inline void validateTraitOperators(ID owner, const ImplementedTrait& impl, const NameIndex::TypeMembers& members) {
            const auto matching = [&](DeclarationRef ref, const std::vector<DeclarationRef>& list) -> std::optional<DeclarationRef> {
                const auto& op = operatorDecl(ref);
                for (auto other : list) {
                    const auto& candidate = operatorDecl(other);
                    if (op.operation.spelling != candidate.operation.spelling || op.parameters.items.size() != candidate.parameters.items.size()) continue;
                    if (
                        op.operation.conversion
                        && (
                            !candidate.operation.conversion
                            || conversionTarget(ref, owner, impl.identity) != conversionTarget(other, owner, impl.identity)
                        )
                    ) continue;
                    if (std::ranges::equal(op.parameters.items, candidate.parameters.items, {}, &Parameter::receiver, &Parameter::receiver)) return other;
                }
                return {};
            };
            for (auto ref : members.operators)
                if (!operatorDecl(ref).body && !matching(ref, impl.operators))
                    fail(impl.at, "type.trait-required", "A required operator is missing.");
            for (auto ref : impl.operators) {
                const auto declared = matching(ref, members.operators);
                const auto at = operatorDecl(ref).operation.at.source;
                if (!declared) fail(at, "type.trait-member", "The trait does not declare this operator.");
                else if (!matchingSignature(*declared, ref, owner, impl.identity))
                    fail(at, "type.trait-signature", "The operator signature does not match the trait.");
            }
        }

        inline ID traitMember(TypedExpression& checked, const SpelledName& name, ID owner, ID trait, bool bound, bool dynamic = false) {
            const auto& members = traits.at(*result.table[trait].declaration);
            const auto at = name.at.source;
            const auto it = members.names.find(name.symbol);
            if (it == members.names.end()) return fail(at, "type.unknown-member", "This trait does not declare the requested member.");
            const auto ref = *identityOf(it->second);
            const auto concrete = runtimeType(owner);
            const auto* impl = owner == trait || validatingDefault() ? nullptr : implementation(concrete, runtimeType(trait));
            if (owner != trait && !impl && !validatingDefault())
                return fail(at, "type.trait-missing", "This type does not implement the requested trait.");
            if ((!current || current->trait != trait) && !members.fieldVisible(name.symbol, at, interner))
                return fail(at, "type.private-field", "This trait member is private.");
            checked.trait = trait;
            if (it->second.kind == "requirement") {
                if (!bound) return fail(at, "type.trait-field", "A field requires a value.");
                if (const auto* record = membersOf(concrete)) {
                    const auto found = record->names.find(name.symbol);
                    if (found != record->names.end()) checked.target = *identityOf(found->second);
                }
                if (dynamic) checked.dispatchSlot = std::ranges::find_if(members.fields, [&](auto f) { return f == ref; }) - members.fields.begin();
                return requirementType(ref, owner, trait);
            }
            const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
            if (bound) {
                if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                    return fail(at, "type.static-receiver", "This function needs a declaration path.");
                const auto& self = fn.parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            checked.target = ref;
            checked.traitDeclaration = ref;
            if (fn.comptimeParameters) {
                checked.traitOwner = owner;
                return deferred;
            }
            if (dynamic) {
                std::size_t slot = members.fields.size();
                for (const auto& [symbol, target] : members.names) {
                    if (symbol == name.symbol) break;
                    if (target.kind == "method") ++slot;
                }
                checked.dispatchSlot = slot;
                checked.builtin = "dispatch";
            }
            const auto signature = traitSignature(ref, owner, trait, {}, &checked);
            if (!impl || signature.index <= inferred.index) return signature;
            auto target = traitMethod(concrete, *impl, ref, at);
            if (!target) return deferred;
            checked.target = target->declaration;
            checked.instance = target->instance;
            return signature;
        }

        inline ID fallbackMethod(TypedExpression& checked, const SpelledName& name, ID owner) {
            const auto* entries = implementationsFor(owner);
            const ImplementedTrait* selected = nullptr;
            if (entries) for (const auto& entry : *entries) {
                if (!traitVisible(name.at.source, entry.identity) || (!entry.forwarded && !implementationEnabled(entry.implementation, owner))) continue;
                const auto& members = traits.at(*result.table[entry.identity].declaration).names;
                const auto it = members.find(name.symbol);
                if (it == members.end() || it->second.kind != "method") continue;
                if (selected) return fail(
                    name.at.source,
                    "type.ambiguous-method",
                    "Ambiguous method between " + result.table.spelling(selected->identity) + " and " + result.table.spelling(entry.identity) + "."
                );
                selected = &entry;
            }
            if (selected) return traitMember(checked, name, owner, selected->identity, true);
            const auto* members = membersOf(owner);
            if (!concreteType(owner) || (members && !members->completeBody)) return deferred;
            return fail(name.at.source, "type.unknown-member", "This type does not declare the requested member.");
        }

        inline bool includesTrait(ID alias, ID trait) const {
            const auto& shape = result.table[alias];
            if (shape.form != TypeForm::TraitCombination) return alias == trait;
            return std::ranges::any_of(shape.parts, [&](ID part) { return includesTrait(part, trait); });
        }

        inline bool traitVisible(SourceRange at, ID trait) {
            const auto& scope = index.graph.files.at(at.file);
            const auto declaration = declarationOf(trait);
            if (scope.module == index.graph.files.at(declaration.file).module) return true;
            const auto namesTrait = [&](const auto& entry) {
                const auto* ref = std::get_if<DeclarationRef>(&entry.second);
                if (!ref) return false;
                if (*ref == declaration) return true;
                const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
                return alias && alias->trait && includesTrait(declarationType(*ref), trait);
            };
            if (std::ranges::any_of(scope.imports, namesTrait) || std::ranges::any_of(index.graph.modules[scope.module.index].names, namesTrait)) return true;
            const auto found = localTraits.find(at.file);
            return found != localTraits.end()
                && std::ranges::any_of(
                    found->second,
                    [&](const auto& entry) {
                        const auto& [range, target] = entry;
                        return range.begin <= at.begin && at.end <= range.end && includesTrait(declarationType(target), trait);
                    }
                );
        }

        inline const OperatorDecl& operatorDecl(DeclarationRef ref) const {
            return std::get<OperatorDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
        }

        inline ID conversionTarget(DeclarationRef ref, ID owner, ID trait) {
            const auto sig = traitSignature(ref, owner, trait);
            return sig.index <= inferred.index ? sig : result.table[sig].parts.front();
        }

        inline std::optional<DeclarationRef> findOperator(
            const std::vector<DeclarationRef>& operators,
            std::string_view name,
            std::size_t count,
            std::size_t receiver,
            ID conversion = deferred,
            ID owner = deferred,
            ID trait = deferred
        ) {
            for (auto ref : operators) {
                const auto& op = operatorDecl(ref);
                if (op.parameters.items.size() != count || !op.parameters.items[receiver].receiver) continue;
                if (op.operation.spelling && interner.text(*op.operation.spelling) == name) return ref;
                if (
                    op.operation.conversion
                    && conversion != deferred
                    && (trait == deferred ? type(ref.file, *op.operation.conversion) : conversionTarget(ref, owner, trait)) == conversion
                ) return ref;
            }
            return {};
        }

        inline std::optional<DeclarationRef> ownOperator(ID owner, std::string_view name, std::size_t count = 1, std::size_t receiver = 0, ID conversion = deferred) {
            const auto* members = membersOf(owner);
            return members ? findOperator(members->operators, name, count, receiver, conversion) : std::nullopt;
        }

        inline void validateIndex(DeclarationRef ref, ID owner, ID sig) {
            const auto& op = operatorDecl(ref);
            if (!op.operation.spelling || sig.index <= inferred.index) return;
            const auto name = interner.text(*op.operation.spelling);
            const bool slice = name == "[..]" || name == "[..]!";
            if (!slice && name != "[]" && name != "[]!") return;
            const bool mut = name.ends_with('!');
            const auto at = op.operation.at.source;
            const auto& parts = result.table[sig].parts;
            const auto usize = result.table.primitive("usize");
            const auto parameter = slice ? result.table.wrap(TypeForm::Range, usize) : usize;
            if (
                parts.size() != 3
                || parts[2] != parameter
                || !op.parameters.items.front().receiver
                || op.parameters.items.front().mutableReceiver != mut
                || op.parameters.items.front().transfer
            ) {
                fail(at, "type.index-signature", "Expected the appropriate self receiver and a " + result.table.spelling(parameter) + " parameter.");
                return;
            }
            const auto& returned = result.table[parts.front()];
            if (
                returned.form != (slice ? TypeForm::Slice : TypeForm::Pointer)
                || (mut && result.table[returned.parts.front()].form != TypeForm::Mutable)
            ) {
                fail(
                    at,
                    "type.index-result",
                    slice ?
                        "A slicing operator must return a slice with the required mutability."
                        : "An indexing operator must return a non-nullable pointer with the required mutability."
                );
                return;
            }
            if (!mut) return;
            if (auto read = ownOperator(owner, slice ? "[..]" : "[]", 2, 0)) {
                const auto readSig = operatorSignature(*read, owner);
                if (readSig.index <= inferred.index) return;
                const auto& other = result.table[result.table[readSig].parts.front()];
                if (other.form == returned.form && result.table.valueType(other.parts.front()) != result.table.valueType(returned.parts.front()))
                    fail(at, "type.index-result", "Read and write operators must agree on the element type.");
            }
        }

        inline ID operatorSignature(DeclarationRef ref, ID owner) {
            if (result.table[owner].form == TypeForm::TraitSelf) return traitSignature(ref, owner, result.table[owner].parts.front());
            if (owner == ownerType(ref.file, ref.declaration)) return declarationType(ref);
            const auto& op = operatorDecl(ref);
            const auto returns = op.result ? op.result : op.operation.conversion;
            if (!returns || op.comptimeParameters || op.condition || !concreteType(owner)) return deferred;
            if (const auto* impls = implementationsFor(owner)) for (const auto& impl : *impls) {
                const auto& candidates = impl.forwarded ? impl.operators : impl.defaults;
                if (!std::ranges::any_of(candidates, [&](auto candidate) { return candidate == ref; })) continue;
                if (!impl.forwarded && !implementationEnabled(impl.implementation, owner)) continue;
                const auto target = traitMethod(owner, impl, ref, impl.at);
                if (!target) return deferred;
                result.operatorInstances[{ref.file, ref.declaration.index, owner}] = target->instance;
                return result.instances[target->instance].signature;
            }
            if (!op.body) return deferred;
            auto [it, inserted] = result.operatorInstances.try_emplace({ref.file, ref.declaration.index, owner}, result.instances.size());
            if (!inserted) return result.instances[it->second].signature;
            const auto at = ast(ref.file).decls[ref.declaration.index].source;
            auto& instance = result.instances.emplace_back(FunctionInstance{at, ref.declaration, {owner}, deferred, {}});
            instance.owner = owner;
            auto saved = std::exchange(current, &instance);
            auto savedScope = std::exchange(local, {});
            const auto savedID = std::exchange(currentID, it->second);
            instance.signature = signature(ref.file, *returns, op.parameters, TypeForm::Closure, owner);
            local = std::move(savedScope);
            current = saved;
            currentID = savedID;
            validateIndex(ref, owner, instance.signature);
            return instance.signature;
        }

        inline bool builtinOperator(ID owner, std::string_view op, std::size_t count) {
            const auto& t = result.table[owner];
            const bool number = TypeTable::width(t.name) != 0, integer = number && !t.name.starts_with('f');
            if (op == "!") return integer || t.name == "bool" || t.form == TypeForm::Nullable || ownOperator(owner, "if").has_value();
            if (op == "==" || op == "!=") {
                if (const auto* m = membersOf(owner); m && m->enumeration) return result.table[enumTag(*m)].name != "void";
                return number
                    || t.name == "bool"
                    || t.form == TypeForm::Array
                    || t.form == TypeForm::Pointer
                    || t.form == TypeForm::Nullable
                    || t.form == TypeForm::Function
                    || t.form == TypeForm::Closure;
            }
            if (op == "%" || op == "&" || op == "|" || op == "^" || op == "<<" || op == ">>") return integer;
            if (count == 1 && op == "-") return number && !t.name.starts_with('u');
            if (op == "+" || op == "-") return number || (count == 2 && t.form == TypeForm::Pointer);
            return number && (op == "*" || op == "/" || op == "<" || op == ">" || op == "++" || op == "--");
        }

        struct OperatorMatch {
            std::optional<DeclarationRef> ref;
            bool ambiguous = false;
            std::optional<ID> trait{};
            std::optional<std::size_t> instance{};
        };

        inline OperatorMatch lookupOperator(
            SourceRange at,
            ID owner,
            std::string_view op,
            std::size_t count,
            std::size_t receiver,
            std::optional<ID> trait = {},
            ID conversion = deferred
        ) {
            if (result.table[owner].form == TypeForm::TraitSelf) {
                const auto required = result.table[owner].parts.front();
                if (trait && *trait != required) return {};
                const auto& operators = traits.at(*result.table[required].declaration).operators;
                return {findOperator(operators, op, count, receiver, conversion, owner, required), false, required};
            }
            if (!trait) {
                if (auto ref = ownOperator(owner, op, count, receiver, conversion)) return {ref};
                if (op == "if" || builtinOperator(owner, op, count)) return {};
            }
            OperatorMatch match{};
            const auto* impls = implementationsFor(owner);
            if (!impls) return {};
            for (const auto& impl : *impls) {
                if ((trait ? impl.identity != *trait : !traitVisible(at, impl.identity)) || (!impl.forwarded && !implementationEnabled(impl.implementation, owner))) continue;
                auto ref = findOperator(impl.operators, op, count, receiver, conversion, owner, impl.identity);
                if (!ref) ref = findOperator(impl.defaults, op, count, receiver, conversion, owner, impl.identity);
                if (ref) {
                    if (match.ref) return {{}, true};
                    if (operatorDecl(*ref).comptimeParameters) {
                        const auto& members = traits.at(*result.table[impl.identity].declaration);
                        ref = findOperator(members.operators, op, count, receiver, conversion, owner, impl.identity);
                    }
                    match.ref = ref;
                    match.trait = impl.identity;
                }
            }
            return match;
        }

        // A generic operator has one fixed receiver and at most one other
        // operand. Use the method deduction rules for that operand. The chosen
        // instance belongs to this expression, since one owner can use several.
        inline ID selectOperator(
            FileID file,
            ExprID id,
            OperatorMatch& match,
            ID owner,
            std::size_t receiver,
            std::optional<ExprID> operand = {},
            ID actual = deferred,
            ArgumentFailure* rejected = nullptr,
            const ComptimeArgumentList* explicitArgs = nullptr
        ) {
            const auto ref = *match.ref;
            const auto& op = operatorDecl(ref);
            if (!op.comptimeParameters) {
                if (explicitArgs) return fail(explicitArgs->at.source, "type.argument-count", "This operator has no compile-time parameters.");
                return operatorSignature(ref, owner);
            }
            const auto at = ast(file).exprs[id.index].source;
            auto pattern = methodPattern(ref);
            if (!pattern) return deferred;
            pattern->signature = traitSignature(ref, owner, match.trait, pattern->parameters);
            if (pattern->signature.index <= inferred.index) return pattern->signature;
            const auto& parts = result.table[pattern->signature].parts;
            const auto& params = *op.comptimeParameters;
            Deduction deduction{params, *pattern};
            auto& types = deduction.types;
            if (explicitArgs) {
                if (auto issue = explicitArguments(file, *explicitArgs, params, *pattern, types, deduction.fixed, owner, match.trait, &deduction.pending, &deduction.argumentPatterns))
                    return *issue;
            }
            if (operand) {
                const auto other = result.table.valueType(parts[receiver ? 1 : 2]);
                const auto kind = actual == deferred ? argumentKind(file, *operand) : ArgumentKind::Typed;
                const bool indexed = op.operation.spelling && interner.text(*op.operation.spelling).starts_with('[');
                deduction.inputs.push_back({
                    *operand,
                    other,
                    kind,
                    indexed ? ExpressionUse::Index : ExpressionUse::Value,
                    actual == deferred ? std::nullopt : std::optional{actual}
                });
            }
            const auto signature = deduceSignature(file, id, fixedType(deferred), deduction, DeductionMode::Final, {}, owner, match.trait, rejected);
            if (signature.index <= inferred.index) return signature;
            if (!requirements(params, types, at, owner, match.trait, rejected)) return rejected ? deferred : error;
            if (validatingDefault()) return signature;
            const auto concrete = runtimeType(owner);
            for (auto& arg : types) arg = runtimeType(arg);
            if (match.trait) {
                const auto* impl = implementation(concrete, runtimeType(*match.trait));
                if (!impl) return fail(at, "type.trait-missing", "This type does not implement the requested trait.");
                const auto target = traitMethod(concrete, *impl, ref, at, types);
                if (!target) return error;
                match.ref = target->declaration;
                match.instance = target->instance;
            }
            else {
                types.insert(types.begin(), concrete);
                match.instance = functionInstance(at, ref, types, runtimeType(signature), concrete);
                if (!match.instance) return error;
            }
            return signature;
        }

        inline std::optional<ID> operatorExpression(
            FileID file,
            ExprID id,
            std::string_view op,
            ExprID lhs,
            ID left,
            std::optional<ExprID> rhs = {},
            ID right = deferred
        ) {
            const auto at = ast(file).exprs[id.index].source;
            if (result.table[left].form == TypeForm::TraitImplementation || result.table[right].form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            const std::size_t count = rhs ? 2 : 1;
            OperatorMatch selected{};
            ArgumentFailure rejected;
            ID selectedSignature = deferred;
            for (std::size_t receiver = 0; receiver < count; ++receiver) {
                const auto owner = receiver ? right : left;
                auto match = lookupOperator(at, owner, op, count, receiver);
                if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
                if (!match.ref || selected.ref) continue;
                const auto candidate = selectOperator(file, id, match, owner, receiver, receiver ? lhs : rhs, receiver ? left : right, &rejected);
                if (candidate == error) return error;
                const auto& signature = result.table[candidate];
                if (signature.parts.size() != count + 1) continue;
                if (rhs && !result.table.accepts(signature.parts[receiver ? 1 : 2], receiver ? left : right, false)) continue;
                selected = match;
                selectedSignature = candidate;
            }
            if (!selected.ref && rejected.parameter) return argumentFailure(at, rejected);
            if (!selected.ref) return {};
            const auto& signature = result.table[selectedSignature];
            if (rhs && !operatorDecl(*selected.ref).comptimeParameters) {
                const auto slot = operatorDecl(*selected.ref).parameters.items.front().receiver ? 1u : 0u;
                const auto other = slot ? *rhs : lhs;
                const auto actual = slot ? right : left;
                const auto expected = signature.parts[slot + 1];
                if ((actual == deferred ? expression(file, other, fixedType(expected)) : finish(file, other, actual, expected, false)) == error) return error;
            }
            record(file, id).target = selected.ref;
            record(file, id).instance = selected.instance;
            return signature.parts.front();
        }

        inline ID condition(FileID file, ExprID expr, ID actual) {
            if (actual == error || actual == deferred) return actual;
            const auto& shape = result.table[actual];
            if (shape.name == "^" || shape.name == "bool" || shape.form == TypeForm::Nullable || shape.form == TypeForm::TraitImplementation) return result.table.primitive("bool");
            if (const auto* members = membersOf(actual)) {
                if (auto op = ownOperator(actual, "if")) {
                    OperatorMatch match{op};
                    const auto sig = selectOperator(file, expr, match, actual, 0);
                    if (sig == deferred || sig == error) return sig;
                    record(file, expr).condition = op;
                    record(file, expr).conditionInstance = match.instance;
                    return result.table.primitive("bool");
                }
                if (!members->complete) return deferred;
            }
            return fail(ast(file).exprs[expr.index].source, "type.condition", "A condition requires a value with op if.");
        }

        inline bool validPointee(ID trait, SourceRange at) {
            const auto& members = traits.at(*result.table[trait].declaration);
            const auto valid = [&](DeclarationRef ref, std::string name) {
                const auto& syntax = syntaxOf(ref);
                const auto* fn = std::get_if<FunctionDecl>(&syntax);
                const auto* op = std::get_if<OperatorDecl>(&syntax);
                const auto& params = fn ? fn->parameters : op->parameters;
                const auto receiver = std::ranges::find_if(params.items, [](const auto& p) { return p.receiver; });
                if (receiver != params.items.end() && !receiver->transfer && !(fn ? fn->comptimeParameters : op->comptimeParameters) && !mentionsSelf(ref))
                    return true;
                fail(at, "type.trait-pointer", "'" + name + "' cannot be dispatched through a trait pointer.");
                return false;
            };
            for (const auto& [name, member] : members.names) {
                const auto ref = *identityOf(member);
                if (member.kind == "method" && !valid(ref, std::string(interner.text(name)))) return false;
                if (member.kind == "requirement" && mentionsSelf(ref)) {
                    fail(at, "type.trait-pointer", "Field '" + std::string(interner.text(name)) + "' uses type(self) and cannot be accessed through a trait pointer.");
                    return false;
                }
            }
            for (auto op : members.operators)
                if (!valid(op, "op" + (operatorDecl(op).operation.spelling ? std::string(interner.text(*operatorDecl(op).operation.spelling)) : std::string(" as")))) return false;
            return true;
        }

        inline bool dispatchTable(ID owner, ID trait, SourceRange at) {
            if (result.table[owner].form == TypeForm::TraitSelf) {
                if (validatingDefault()) return true;
                owner = runtimeType(owner);
                trait = runtimeType(trait);
            }
            const auto key = std::pair{owner, trait};
            if (result.dispatchTables.contains(key)) return true;
            const auto* impl = implementation(owner, trait);
            if (!impl) return false;
            const auto& members = traits.at(*result.table[trait].declaration);
            DispatchTable table;
            for (auto ref : members.fields) {
                const auto& field = std::get<FieldRequirementDecl>(syntaxOf(ref));
                if (!field.name) return false;
                table.fields.emplace_back(interner.text(field.name->symbol));
            }
            for (const auto& [name, member] : members.names) {
                if (member.kind != "method") continue;
                const auto method = traitMethod(owner, *impl, *identityOf(member), at);
                if (!method) return false;
                table.methods.push_back(*method);
            }
            result.dispatchTables.emplace(key, std::move(table));
            return true;
        }

        inline ID conversion(FileID file, ExprID id, const ConversionExpr& cast, ID expected) {
            auto target = type(file, cast.target);
            const auto at = ast(file).exprs[id.index].source;
            if (target == inferred) {
                if (expected == inferred || expected == deferred) return fail(at, "type.cast-target", "The context must determine the target of as auto.");
                target = expected;
            }
            if (result.table.inferredArray(target)) return fail(at, "type.array-length", "A cast target needs fixed array lengths.");
            if (result.table[target].form == TypeForm::Mutable)
                return fail(at, "type.cast-mutability", "Choose binding mutability in the declaration.");
            const auto source = expression(file, cast.operand, fixedType(literals(file).matches(cast.operand) ? target : deferred));
            if (source == error || target == error) return error;
            if (source == deferred || target == deferred) return deferred;
            if (result.table[source].name == "^") return source;
            const auto& from = result.table[source];
            const auto& to = result.table[target];
            if (source == target && !literals(file).matches(cast.operand))
                result.diagnostics.push_back({"type.redundant-cast", "This value already has the target type.", at, {}, DiagnosticSeverity::Warning});
            if (result.table.sameShape(source, target)) {
                record(file, id).constantBits = record(file, cast.operand).constantBits;
                return target;
            }
            if (TypeTable::width(from.name) && TypeTable::width(to.name)) {
                if (const auto bits = record(file, cast.operand).constantBits)
                    record(file, id).constantBits = result.table.convertBits(*bits, source, target);
                return target;
            }
            const auto pointee = [&](ID value) -> std::optional<ID> {
                if (result.table[value].form == TypeForm::Nullable) value = result.table[value].parts.front();
                if (result.table[value].form == TypeForm::Pointer) return result.table[value].parts.front();
                return {};
            };
            const auto a = pointee(source), b = pointee(target);
            const auto unit = result.table.primitive("void");
            if (a && to.name == "usize") return target;
            if (b && *b == unit && to.form == TypeForm::Nullable && from.name == "usize") return target;
            if (const auto trait = result.table.pointedTrait(target); trait != deferred) {
                if (
                    !a
                    || from.form != to.form
                    || (result.table[*a].form == TypeForm::Mutable) != (result.table[*b].form == TypeForm::Mutable)
                    || *a == unit
                    || !dispatchTable(result.table.valueType(*a), trait, at)
                )
                    return fail(at, "type.trait-cast", "A trait pointer needs a pointer to an implementing type with the same mutability and nullability.");
                return target;
            }
            if (a && b && from.form == to.form && (*a == unit || *b == unit)) return target;
            if (from.form == TypeForm::Closure && to.form == TypeForm::Function && from.parts == to.parts && from.transfers == to.transfers) {
                setConstant(file, id, knownValue(file, cast.operand, target));
                return target;
            }
            if (from.form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be converted by an operator.");
            auto match = lookupOperator(at, source, {}, 1, 0, {}, target);
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this conversion.");
            if (match.ref) {
                const auto sig = selectOperator(file, id, match, source, 0);
                if (sig == deferred || sig == error) return sig;
                record(file, id).target = match.ref;
                record(file, id).instance = match.instance;
                return target;
            }
            if (membersOf(source) && !membersOf(source)->complete) return deferred;
            return fail(at, "type.cast", "Cannot convert " + result.table.spelling(source) + " to " + result.table.spelling(target) + " with as.");
        }

        inline bool incompleteCType(ID id) const {
            const auto& shape = result.table[result.table.valueType(id)];
            if (!shape.declaration) return false;
            const auto* c = index.cImports.external({shape.declaration->first, DeclID{shape.declaration->second}});
            return c && c->incomplete;
        }
        inline ID valueTypeAt(ID id, SourceRange at) {
            const auto value = result.table.valueType(id);
            if (
                result.table[value].form == TypeForm::TraitCombination
                || (result.table[value].form == TypeForm::Trait && (!current || current->trait != value))
            )
                return fail(at, "type.trait-value", "A trait has no standalone runtime value. Use a trait pointer.");
            if (!incompleteCType(id)) return id;
            const auto site = *result.table[result.table.valueType(id)].declaration;
            return fail(at, "type.c-incomplete", "An incomplete C type can only be used behind a pointer. C declaration at " + index.cImports.origins.at(site).spelling() + ".");
        }

        inline bool zeroSize(ID id, std::set<ID>& visiting) {
            id = result.table.valueType(id);
            const auto& shape = result.table[id];
            if (shape.name == "void") return true;
            if (shape.form == TypeForm::Array) return shape.length == 0 || zeroSize(shape.parts.front(), visiting);
            if (shape.form != TypeForm::Nominal || !concreteType(id)) return false;
            for (auto parent : visiting)
                if (result.table[parent].declaration == shape.declaration && !hasTypeArgument(parent, id)) return false;
            const auto layout = layoutMembers(id);
            if (!layout || (layout->tag && result.table[*layout->tag].name != "void")) return false;
            visiting.insert(id);
            const bool empty = std::ranges::all_of(layout->elements, [&](ID element) { return zeroSize(element, visiting); });
            visiting.erase(id);
            return empty;
        }

        inline ID pointerAccess(ID pointer, SourceRange at) {
            if (result.table[pointer].form == TypeForm::Nullable)
                return fail(at, "type.nullable-pointer", "Unwrap the nullable pointer before accessing its elements.");
            const auto element = result.table[pointer].parts.front();
            if (result.table.pointedTrait(pointer) != deferred) return fail(at, "type.pointer-size", "A trait pointer has no fixed element size.");
            if (valueTypeAt(element, at) == error) return error;
            std::set<ID> visiting;
            return zeroSize(element, visiting) ? fail(at, "type.pointer-size", "Pointer arithmetic needs a nonzero element size.") : element;
        }

        inline bool pointerOffset(FileID file, ExprID id, ID value) {
            const auto& name = result.table[value].name;
            const auto target = result.table.primitive(name.starts_with('i') ? "isize" : "usize");
            if (value == target) return true;
            if (TypeTable::width(name) > TypeTable::width(result.table[target].name)) {
                fail(ast(file).exprs[id.index].source, "type.pointer-offset", "The integer offset exceeds the pointer width.");
                return false;
            }
            auto& checked = record(file, id);
            checked.conversions.push_back({"widen", target});
            return true;
        }

        inline ID foldedBinary(FileID file, ExprID id, ExprID lhs, ExprID rhs, std::string_view op, ID value) {
            const auto& left = record(file, lhs);
            const auto& right = record(file, rhs);
            if (!left.constantBits || !right.constantBits) return value;
            if (result.table[value].name.starts_with('f')) {
                const auto a = result.table.convertBits(*left.constantBits, left.type, value);
                const auto b = result.table.convertBits(*right.constantBits, right.type, value);
                const auto compute = [&](auto x, auto y) {
                    if (op == "+") return x + y;
                    if (op == "-") return x - y;
                    if (op == "*") return x * y;
                    return x / y;
                };
                if (result.table[value].name == "f32")
                    record(file, id).constantBits = std::bit_cast<std::uint32_t>(compute(std::bit_cast<float>(static_cast<std::uint32_t>(a)), std::bit_cast<float>(static_cast<std::uint32_t>(b))));
                else record(file, id).constantBits = std::bit_cast<std::uint64_t>(compute(std::bit_cast<double>(a), std::bit_cast<double>(b)));
                return value;
            }
            if (!integerType(value)) return value;
            const auto integer = [&](ID type) {
                const auto& name = result.table[type].name;
                return IntegerValue{TypeTable::width(name), name.starts_with('i')};
            };
            const auto bits = integer(value).apply(
                op,
                integer(left.type).extend(*left.constantBits),
                integer(right.type).extend(*right.constantBits),
                wrapping
            );
            if (!bits) return fail(ast(file).exprs[id.index].source, "type.integer-operation", "This constant integer operation exceeds its range or divides by zero.");
            record(file, id).constantBits = bits;
            return value;
        }

        inline ID binaryType(FileID file, ExprID id, ExprID lhs, ExprID rhs, std::string_view op, std::optional<ID> placeType = {}) {
            if (op == "&&" || op == "||") {
                auto left = condition(file, lhs, expression(file, lhs));
                auto right = condition(file, rhs, expression(file, rhs));
                if (left == error || right == error) return error;
                const auto a = knownCondition(file, lhs), b = knownCondition(file, rhs);
                if (a && b) record(file, id).constantBits = op == "&&" ? *a && *b : *a || *b;
                return result.table.primitive("bool");
            }
            const bool leftLiteral = !placeType && literals(file).matches(lhs);
            const bool rightLiteral = literals(file).matches(rhs);
            auto left = placeType ? *placeType : leftLiteral ? deferred : expression(file, lhs);
            auto right = rightLiteral ? deferred : expression(file, rhs);
            if (left == error || right == error) return error;
            if (result.table[left].name == "^" || result.table[right].name == "^") return result.table.primitive("^");
            if (auto value = operatorExpression(file, id, op, lhs, left, rhs, right)) return *value;
            const auto known = leftLiteral ? right : left;
            const auto pointerLike = [&](ID value) {
                const auto& shape = result.table[value];
                return shape.form == TypeForm::Pointer || (shape.form == TypeForm::Nullable && result.table[shape.parts.front()].form == TypeForm::Pointer);
            };
            if ((pointerLike(left) || pointerLike(right)) && (op == "+" || op == "-")) {
                if (leftLiteral) left = expression(file, lhs);
                if (rightLiteral) right = expression(file, rhs);
                const auto ptr = pointerLike(left) ? left : right;
                if (pointerAccess(ptr, ast(file).exprs[lhs.index].source) == error) return error;
                if (left == right && op == "-") return result.table.primitive("isize");
                auto offset = pointerLike(left) ? right : left;
                if (integerType(offset) && (pointerLike(left) || op == "+")) {
                    const auto offsetID = pointerLike(left) ? rhs : lhs;
                    if (!pointerOffset(file, offsetID, offset)) return error;
                    return ptr;
                }
                if (offset == deferred || offset == error) return offset;
                return fail(ast(file).exprs[rhs.index].source, "type.pointer-offset", "Use an integer offset or subtract pointers of the same type.");
            }
            if (known == deferred) return deferred;
            if (result.table[known].form != TypeForm::Primitive || !TypeTable::width(result.table[known].name)) {
                if (result.table[known].form == TypeForm::Parameter || (membersOf(known) && !membersOf(known)->complete) || (right == deferred && !rightLiteral)) return deferred;
                return fail(ast(file).exprs[id.index].source, "type.binary-operator", "These operands do not support this operator.");
            }
            if (op == "<<" || op == ">>") {
                if (leftLiteral) left = expression(file, lhs, fixedType(known));
                if (result.table[left].name.starts_with('f')) return fail(ast(file).exprs[lhs.index].source, "type.literal-integer", "The shifted operand must be an integer.");
                if (rightLiteral) right = expression(file, rhs, fixedType(result.table.primitive("u" + std::to_string(TypeTable::width(result.table[left].name)))));
                if (left == error || right == error) return error;
                if (right == deferred) return deferred;
                if (!result.table[right].name.starts_with('u')) return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "A typed shift count must be unsigned.");
                const auto count = record(file, rhs).constantBits;
                if (!wrapping && count && *count >= TypeTable::width(result.table[left].name))
                    return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "The shift count must be smaller than the operand width.");
                return foldedBinary(file, id, lhs, rhs, op, left);
            }
            if (op != "+" && op != "-" && op != "*" && op != "/" && op != "%" && op != "&" && op != "|" && op != "^") return deferred;
            if (leftLiteral) left = expression(file, lhs, fixedType(known));
            if (rightLiteral) right = expression(file, rhs, fixedType(known));
            if (left == error || right == error) return error;
            if (left == deferred || right == deferred) return deferred;
            if (result.table[right].form != TypeForm::Primitive || !TypeTable::width(result.table[right].name)) {
                if (result.table[right].form == TypeForm::Parameter || (membersOf(right) && !membersOf(right)->complete)) return deferred;
                return fail(ast(file).exprs[rhs.index].source, "type.binary-operator", "The right operand must be numeric.");
            }
            if ((op == "%" || op == "&" || op == "|" || op == "^") && (result.table[left].name.starts_with('f') || result.table[right].name.starts_with('f')))
                return fail(ast(file).exprs[rhs.index].source, "type.literal-integer", "This operator requires integer operands.");
            if (result.table.accepts(left, right, false)) {
                finish(file, rhs, right, left, false);
                return foldedBinary(file, id, lhs, rhs, op, left);
            }
            if (result.table.accepts(right, left, false)) {
                finish(file, lhs, left, right, false);
                return foldedBinary(file, id, lhs, rhs, op, right);
            }
            return fail(ast(file).exprs[rhs.index].source, "type.mismatch", "These numeric operands have no common type.");
        }

        // An index used as a receiver is typed before we know whether the
        // member needs self!. Propagate the final access through fields and
        // nested indices without checking the index expressions again.
        inline bool projectionAccess(FileID file, ExprID id, bool mut) {
            for (;;) {
                id = ungroup(file, id);
                const auto& node = ast(file).exprs[id.index];
                if (const auto* member = std::get_if<MemberExpr>(&node.syntax)) {
                    if (member->dereference) return true;
                    id = member->operand;
                    continue;
                }
                if (std::holds_alternative<TraitQueryExpr>(node.syntax)) {
                    const auto receiver = record(file, id).traitReceiver;
                    if (!receiver) return true;
                    id = *receiver;
                    continue;
                }
                const auto* index = std::get_if<IndexExpr>(&node.syntax);
                if (!index) return true;
                auto& checked = record(file, id);
                const auto owner = record(file, index->operand).type;
                const auto form = result.table[owner].form;
                if (form == TypeForm::Pointer || form == TypeForm::Slice) mut = false;
                if (checked.target && checked.type.index > inferred.index) {
                    const auto& params = operatorDecl(*checked.target).parameters.items;
                    if (params.empty()) return false;
                    const bool selected = params.front().mutableReceiver;
                    if (checked.rangeType != deferred) mut = selected;
                    else if (mut != selected) {
                        auto match = lookupOperator(node.source, owner, mut ? "[]!" : "[]", 2, 0);
                        if (!match.ref) {
                            if (match.ambiguous) fail(node.source, "type.ambiguous-operator", "More than one visible trait supplies this indexing operator.");
                            else fail(node.source, "type.index", "This value has no matching index operator.");
                            return false;
                        }
                        const auto sig = selectOperator(file, id, match, owner, 0, index->index, result.table.primitive("usize"));
                        if (sig.index <= inferred.index) return false;
                        checked.target = match.ref;
                        checked.instance = match.instance;
                    }
                }
                id = index->operand;
            }
        }

        inline bool mutableStorage(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index];
            if (category(file, id) == ValueCategory::Prvalue) return true;
            if (const auto* member = std::get_if<MemberExpr>(&node.syntax); member && !member->dereference) return mutableStorage(file, member->operand);
            if (const auto* index = std::get_if<IndexExpr>(&node.syntax)) {
                const auto& container = result.table[record(file, index->operand).type];
                if (container.form == TypeForm::Array) return mutableStorage(file, index->operand);
                if (container.form == TypeForm::Slice || container.form == TypeForm::Pointer) return result.table[container.parts.front()].form == TypeForm::Mutable;
                if (auto target = record(file, id).target) {
                    const auto& params = operatorDecl(*target).parameters.items;
                    return !params.empty() && params.front().mutableReceiver;
                }
            }
            if (const auto* name = use(file, id)) {
                if (const auto* ref = identity(name)) return result.table[declarationType(*ref)].form == TypeForm::Mutable;
                if (name->target.binding) {
                    const auto at = *name->target.binding;
                    auto& bindings = scope(at).bindings;
                    auto it = bindings.find({at.file, at.begin});
                    return it != bindings.end() && result.table[it->second].form == TypeForm::Mutable;
                }
            }
            return false;
        }

        inline ID enumTag(const NameIndex::TypeMembers& members) {
            for (auto ref : members.blocks) {
                const auto& decl = std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                if (decl.tagType) return type(ref.file, *decl.tagType);
            }
            return inferred;
        }

        inline ID memberType(FileID file, ExprID id, ID owner, const MemberExpr& member) {
            if (owner == error || result.table[owner].name == "^") return owner;
            if (!member.member.name || owner == deferred) return deferred;
            const auto& name = *member.member.name;
            auto& checked = record(file, id);
            if (member.dereference) {
                if (result.table[owner].form != TypeForm::Pointer) return fail(name.at.source, "type.member-pointer", "The arrow requires a non-nullable pointer.");
                owner = result.table.valueType(result.table[owner].parts.front());
            }
            const auto& shape = result.table[owner];
            if (shape.form == TypeForm::TraitImplementation) {
                checked.traitReceiver = record(file, ungroup(file, member.operand)).traitReceiver;
                if (!checked.traitReceiver) return fail(name.at.source, "type.trait-receiver", "A method or field needs an instance.");
                return traitMember(checked, name, shape.parts[0], shape.parts[1], true);
            }
            if (shape.form == TypeForm::Trait) return traitMember(checked, name, owner, owner, true, member.dereference);
            if (shape.form == TypeForm::TraitSelf) return traitMember(checked, name, owner, shape.parts.front(), true);
            if (shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange) {
                const auto word = interner.text(name.symbol);
                if (word == "start" || word == "end") {
                    checked.builtin = word;
                    return shape.parts.front();
                }
            }
            if (shape.form == TypeForm::Slice) {
                auto word = interner.text(name.symbol);
                ID value = deferred;
                if (word == "len") value = result.table.primitive("usize");
                else if (word == "ptr") value = result.table.wrap(TypeForm::Pointer, shape.parts.front());
                if (value != deferred) {
                    checked.receiver = "self";
                    checked.builtin = word;
                    return callableType({TypeForm::Closure, {}, {value}});
                }
            }
            const auto* members = membersOf(owner);
            if (!members) return fallbackMethod(checked, name, owner);
            const auto it = members->names.find(name.symbol);
            if (it == members->names.end()) return fallbackMethod(checked, name, owner);
            const auto* ref = identityOf(it->second);
            if (!ref) return deferred;
            checked.target = *ref;
            if (it->second.kind == "variant") {
                if (enumTag(*members) != result.table.primitive("void")) return fail(name.at.source, "type.payload-access", "Only an untagged enum exposes its payload as a member.");
                const auto& decl = std::get<EnumDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                const auto& item = std::get<Variant>(decl.body.variants[ref->declarator]);
                return item.payload ? specializeType(owner, type(ref->file, *item.payload)) : error;
            }
            if (!memberVisible(*members, name.symbol, name.at.source)) return fail(name.at.source, "type.private-field", "This member is private here.");
            if (it->second.kind == "method") {
                const auto& fn = std::get<FunctionDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                    return fail(name.at.source, "type.static-receiver", "Call a static member through its type path.");
                const auto& self = fn.parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            if (it->second.kind == "method" && !shape.parts.empty()) {
                const auto& fn = std::get<FunctionDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                if (fn.comptimeParameters || !concreteType(owner)) return deferred;
                return instantiateMethod(file, id, ast(file).exprs[id.index].source, *ref, fn, owner);
            }
            return specializeType(owner, declarationType(*ref));
        }

        static inline SourceRange closing(SourceRange at) {
            if (at.end > at.begin) at.begin = at.end - 1;
            return at;
        }

        inline const FieldBinding& fieldBinding(DeclarationRef ref) const {
            return std::get<FieldDecl>(ast(ref.file).decls[ref.declaration.index].syntax).fields[ref.declarator];
        }

        std::map<Site, Diagnostic> defaultDiagnostics;
        std::set<Site> defaultErrors;
        std::vector<std::pair<SourceRange, Site>> defaultReads;
        struct DefaultEvaluation {
            SourceRange expression;
            std::optional<SourceRange> address{};
            bool pendingCondition = false;

            inline bool contains(SourceRange at) const {
                return expression.file == at.file && expression.begin <= at.begin && at.end <= expression.end;
            }
        };
        DefaultEvaluation* evaluatingDefault = nullptr;

        inline ID rejectDefault(SourceRange at, std::optional<SourceRange> address = {}) {
            const Site site{at.file, at.begin};
            if (defaultErrors.contains(site)) return error;
            if (address)
                defaultDiagnostics.try_emplace(site, "type.default-address", "Field and parameter defaults cannot contain address constants or string slices.", *address);
            else
                defaultDiagnostics.try_emplace(site, "type.default-constant", "A field or parameter default must be known at compile time.", at);
            return error;
        }

        inline ID checkDefault(FileID file, ExprID id, Expected context) {
            const auto expected = context.type;
            const auto at = ast(file).exprs[id.index].source;
            const Site site{file, at.begin};
            const auto first = result.diagnostics.size();
            const bool contextual = !concreteType(expected);
            const auto want = contextual ? deferred : expected;
            DefaultEvaluation evaluation{at};
            auto* outer = std::exchange(evaluatingDefault, &evaluation);
            const auto actual = constantExpression(file, id, {want, context.pattern});
            evaluatingDefault = outer;

            const auto inside = [&](const Diagnostic& d) {
                return d.severity == DiagnosticSeverity::Error && file == d.range.file && at.begin <= d.range.begin && d.range.end <= at.end;
            };
            auto begin = result.diagnostics.begin() + first;
            // A generic target may be needed to type the initializer (e.g. T x = {}).
            // Its concrete instance will supply the missing context.
            if (evaluation.pendingCondition || (contextual && (actual == error || (actual == deferred && !runtimeInput(file, id))))) {
                result.diagnostics.erase(std::remove_if(begin, result.diagnostics.end(), inside), result.diagnostics.end());
                return deferred;
            }
            if (actual == error || std::any_of(begin, result.diagnostics.end(), inside)) {
                defaultDiagnostics.erase(site);
                if (!defaultErrors.insert(site).second)
                    result.diagnostics.erase(std::remove_if(begin, result.diagnostics.end(), inside), result.diagnostics.end());
                return error;
            }

            const auto value = knownValue(file, id, want);
            if (value == deferred && pendingConstant(file, id)) return deferred;
            if (value != deferred && !needsRelocation(value)) return value;
            if (std::ranges::any_of(names.at(file).diagnostics, inside)) return error;
            if (value != deferred && !evaluation.address) evaluation.address = at;
            return rejectDefault(at, evaluation.address);
        }

        inline bool dependsOnParameter(SourceRange at) const {
            const auto& uses = parameterUses.at(at.file);
            const auto it = std::ranges::lower_bound(uses, at.begin, {}, [](const NameUse* use) { return use->range.begin; });
            return it != uses.end() && (*it)->range.begin < at.end;
        }

        // A dependent default normally waits for substitution. An unconditional
        // runtime input can already be evaluated without a concrete target type.
        inline void checkGenericDefault(FileID file, ExprID expr, ID expected) {
            if (expected == error) return;
            if (dependsOnParameter(ast(file).exprs[expr.index].source) && !runtimeInput(file, expr)) return;
            checkDefault(file, expr, fixedType(expected));
        }

        inline void checkGenericParameters(FileID file, const Parameters& parameters) {
            for (const auto& param : parameters.items) if (param.type)
                for (auto expr : param.defaults) checkGenericDefault(file, expr, type(file, *param.type));
        }

        std::map<std::tuple<ID, FileID, std::size_t>, ID> fieldDefaultValues;

        inline ID fieldDefault(DeclarationRef ref, ID owner, ID element) {
            const auto& field = fieldBinding(ref);
            if (result.table[element].name == "void") return result.table.valueArgument(element, 0);
            if (!field.initializer || !concreteType(element)) return deferred;
            const auto expr = *field.initializer;
            const auto at = ast(ref.file).exprs[expr.index].source;
            const bool dependent = dependsOnParameter(at) || !concreteType(declarationType(ref));
            if (dependent && !concreteType(owner)) return deferred;
            const auto key = std::tuple{dependent ? owner : deferred, ref.file, expr.index};
            const auto [cached, inserted] = fieldDefaultValues.try_emplace(key, deferred);
            if (!inserted) return cached->second;
            if (!evaluatingDefaults.emplace(at.file, at.begin).second)
                return cached->second = fail(at, "type.declaration-cycle", "This field depends on its own default.");

            // Keep specialized expression records for lowering, including any lambda bodies.
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({current, currentID, &callerScope});
            current = nullptr;
            if (dependent) {
                currentID = result.instances.size();
                result.fieldDefaultInstances.emplace(key, currentID);
                current = &result.instances.emplace_back(FunctionInstance{at, ref.declaration, result.table[owner].parts, element, {}});
                current->owner = owner;
            }
            cached->second = checkDefault(ref.file, expr, {element, declarationType(ref)});
            current = constantCallers.back().instance;
            currentID = constantCallers.back().id;
            constantCallers.pop_back();
            local = std::move(callerScope);
            evaluatingDefaults.erase({at.file, at.begin});
            return cached->second;
        }

        // Holes and reflection items can be valid before their value or layout is available.
        inline bool pendingConstant(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            const auto* name = use(file, id);
            const auto& checked = record(file, id);
            if (validatingDefault() && std::holds_alternative<TraitQueryExpr>(syntax)) return true;
            if (checked.layoutType || checked.builtin == "comptime-value" || (name && name->target.kind == "reflection")) return true;
            const auto pendingOperands = [&](ExprID left, ExprID right) {
                bool pending = false;
                for (auto operand : {left, right}) {
                    const auto value = knownValue(file, operand, deferred);
                    if (value != deferred) {
                        if (needsRelocation(value)) return false;
                    } else {
                        if (!pendingConstant(file, operand)) return false;
                        pending = true;
                    }
                }
                return pending;
            };
            if (checked.selectedBranch) return pendingConstant(file, *checked.selectedBranch);
            if (const auto* op = std::get_if<BinaryExpr>(&syntax))
                return !checked.target && pendingOperands(op->left, op->right);
            if (const auto* op = std::get_if<PrefixExpr>(&syntax)) {
                const auto word = interner.text(op->operation);
                return (word == "+" || word == "-" || word == "!" || word == "~") && !checked.target && pendingConstant(file, op->operand);
            }
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return pendingConstant(file, cast->operand);
            if (name && name->target.kind == "variant" && checked.type == deferred)
                if (const auto* ref = identity(name)) return !variantItem(*ref).payload;
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) return init->hole.has_value();
            if (const auto* make = std::get_if<ConstructionExpr>(&syntax)) return pendingConstant(file, make->initializer);
            if (const auto* compare = std::get_if<ComparisonExpr>(&syntax)) {
                const auto denotesType = [&](TypeOrExpr operand) {
                    auto expr = std::get_if<ExprID>(&operand);
                    return !expr || namesType(file, *expr);
                };
                if (denotesType(compare->left) && denotesType(compare->right)) return true;
                const auto* left = std::get_if<ExprID>(&compare->left);
                const auto* right = std::get_if<ExprID>(&compare->right);
                return left && right && !checked.target && !checked.equalityOperator && pendingOperands(*left, *right);
            }
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto* callee = use(file, call->callee);
                if (!callee || callee->target.kind != "reflection" || !callee->name || interner.text(*callee->name) != "tag_of") return false;
                return std::ranges::all_of(
                    call->arguments.items,
                    [&](const auto& arg) {
                        return arg.value && (knownValue(file, *arg.value, deferred) != deferred || pendingConstant(file, *arg.value));
                    }
                );
            }
            return false;
        }

        // Diagnose unconditional runtime inputs even when a constant is never instantiated.
        inline bool runtimeInput(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto* callee = use(file, call->callee);
                return callee
                    && (
                        callee->target.kind == "FunctionDecl"
                        || callee->target.kind == "method"
                        || callee->target.kind == "variable"
                        || callee->target.kind == "parameter"
                    );
            }
            if (const auto* op = std::get_if<BinaryExpr>(&syntax)) return runtimeInput(file, op->left) || runtimeInput(file, op->right);
            if (const auto* op = std::get_if<ComparisonExpr>(&syntax)) {
                const auto runtime = [&](TypeOrExpr operand) {
                    const auto* e = std::get_if<ExprID>(&operand);
                    return e && runtimeInput(file, *e);
                };
                return runtime(op->left) || runtime(op->right);
            }
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                if (runtimeInput(file, branch->head.condition)) return true;
                const auto* yes = std::get_if<ExprID>(&branch->thenBranch);
                const auto* no = std::get_if<ExprID>(&branch->otherwise);
                if (!yes || !no) return true;
                const auto* test = use(file, ungroup(file, branch->head.condition));
                if (test && test->target.kind == "literal" && test->name)
                    return runtimeInput(file, interner.text(*test->name) == "true" ? *yes : *no);
                return runtimeInput(file, *yes) && runtimeInput(file, *no);
            }
            if (const auto* lambda = std::get_if<LambdaExpr>(&syntax)) return !lambda->captures.items.empty();
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return runtimeInput(file, cast->operand);
            if (const auto* op = std::get_if<PrefixExpr>(&syntax))
                return interner.text(op->operation) == "*" || interner.text(op->operation) == "&" || runtimeInput(file, op->operand);
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) return member->dereference || runtimeInput(file, member->operand);
            if (const auto* item = std::get_if<IndexExpr>(&syntax)) return runtimeInput(file, item->operand) || runtimeInput(file, item->index);
            if (const auto* make = std::get_if<ConstructionExpr>(&syntax)) return runtimeInput(file, make->initializer);
            if (const auto* init = std::get_if<InitializerExpr>(&syntax))
                return std::ranges::any_of(init->items, [&](const auto& item) { return item.value && runtimeInput(file, *item.value); });
            const auto* name = use(file, id);
            if (!name) return false;
            if (const auto* ref = identity(name)) {
                if (const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax)) {
                    if (vars->declarators[ref->declarator].comptimeParameters) return false;
                    return index.cImports.external(*ref)
                        || result.table[declarationType(*ref)].form == TypeForm::Mutable
                        || (name->target.binding && addressExposed({ref->file, name->target.binding->begin}));
                }
            }
            if (name->target.kind == "variable" && name->target.status == NameStatus::Local) return bindingValue(*name) == deferred;
            return name->target.kind == "parameter" || name->target.kind == "receiver" || name->target.kind == "capture";
        }

        std::set<Site> invalidConstantSites;
        inline ID invalidConstantInitializer(SourceRange at) {
            if (!invalidConstantSites.emplace(at.file, at.begin).second) return error;
            return fail(at, "type.constant-initializer", "A parametric constant needs a compile-time known initializer.");
        }

        inline std::optional<DeclarationRef> parametricConstant(const NameUse* name) const {
            if (!name) return {};
            if (const auto* ref = identity(name)) {
                const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
                if (vars && vars->declarators[ref->declarator].comptimeParameters) return *ref;
            } else if (name->target.binding && name->target.kind == "constant") {
                const auto at = *name->target.binding;
                const auto it = parametricBindings.find({at.file, at.begin});
                if (it != parametricBindings.end()) return it->second;
            }
            return {};
        }

        inline void checkUninstantiatedConstantUses() {
            // Arity is independent of substitution. Inside a conditional arm its
            // uses are checked by the instance that selects that arm.
            std::map<FileID, SourceRangeIndex> guardedRanges;
            for (const auto& [site, generic] : generics) {
                const auto file = site.first;
                const auto& tree = ast(file);
                const auto& fn = std::get<FunctionDecl>(tree.decls[site.second].syntax);
                if (
                    !fn.body
                    || fn.condition
                    || std::ranges::any_of(
                        result.instances,
                        [&](const auto& i) {
                            return i.source.file == file && i.declaration.index == site.second;
                        }
                    )
                ) continue;
                auto [guardsForFile, inserted] = guardedRanges.try_emplace(file);
                if (inserted) for (const auto& guard : guards.at(file))
                    guardsForFile->second.append(guard.arm.begin, guard.arm.end);
                const auto [first, last] = fn.bodyExpressions;
                for (std::size_t index = first; index < last; ++index) {
                    const ExprID id{index};
                    const auto& node = tree.exprs[index];
                    if (
                        (std::holds_alternative<NameExpr>(node.syntax) || std::holds_alternative<PathExpr>(node.syntax))
                        && parametricConstant(use(file, id))
                        && !typeArguments(file, id)
                        && !guardsForFile->second.contains(node.source)
                    )
                        fail(node.source, "type.constant-arguments", "Supply the arguments of this parametric constant.");
                }
            }
        }

        inline ID constantInstance(FileID file, ExprID id, DeclarationRef ref) {
            const auto at = ast(file).exprs[id.index].source;
            const auto* args = typeArguments(file, id);
            if (!args) return fail(at, "type.constant-arguments", "Supply the arguments of this parametric constant.");
            const auto& definition = ast(ref.file).decls[ref.declaration.index];
            const auto& vars = std::get<VariableDecl>(definition.syntax);
            const auto& item = vars.declarators[ref.declarator];
            const auto& params = *item.comptimeParameters;
            const Site site{ref.file, item.name->at.source.begin};
            const auto generic = parameterPattern({ref.file, ref.declaration.index}, params);
            if (!generic) return deferred;
            std::vector<ID> arguments(params.items.size(), deferred);
            std::vector<bool> supplied(arguments.size());
            if (auto issue = explicitArguments(file, *args, params, *generic, arguments, supplied)) return *issue;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                if (arguments[i] != deferred) continue;
                if (params.items[i].defaults.empty()) return fail(at, "type.constant-arguments", "Supply the missing compile-time argument.");
                arguments[i] = defaultArgument(params, *generic, arguments, i);
                if (arguments[i].index <= inferred.index) return arguments[i];
            }
            const auto lexical = environment(definition.source, ref.declaration);
            const std::optional<std::size_t> parent = lexical.instance ? std::optional{lexical.id} : std::nullopt;
            if (!std::ranges::all_of(arguments, [&](ID argument) { return concreteType(argument); })) return deferred;
            auto [cached, fresh] = constantInstances.try_emplace({site, parent, arguments});
            if (fresh) {
                if (constantCallers.size() >= maxConstantDepth) {
                    cached->second.value = fail(constantUse.value_or(at), "type.constant-depth", "Too many nested parametric constant instantiations.");
                    return error;
                }
                const auto outerUse = constantUse;
                if (!constantUse) constantUse = at;
                auto callerScope = std::exchange(local, {});
                constantCallers.push_back({current, currentID, &callerScope});
                const auto savedSlot = std::exchange(constantSlot, ref.declarator);
                currentID = result.instances.size();
                cached->second.index = currentID;
                current = &result.instances.emplace_back(FunctionInstance{definition.source, ref.declaration, arguments, {}, parent});
                if (lexical.instance) current->owner = lexical.instance->owner;
                for (std::size_t i = 0; i < arguments.size(); ++i) bind(params.items[i].name, fixedType(arguments[i]));
                const auto want = valueTypeAt(type(ref.file, vars.type), ast(ref.file).types[vars.type.index].source);
                const auto actual = constantExpression(ref.file, item.initializer, {want, writtenPattern(ref.file, vars.type, want)});
                auto value = knownValue(ref.file, item.initializer, want);
                if (actual == error || want == error) value = error;
                else if (value == deferred ? !pendingConstant(ref.file, item.initializer) : needsRelocation(value))
                    value = invalidConstantInitializer(ast(ref.file).exprs[item.initializer.index].source);
                cached->second.value = value;
                current->signature = value.index <= inferred.index ? value : result.table[value].parts.front();
                current = constantCallers.back().instance;
                currentID = constantCallers.back().id;
                constantCallers.pop_back();
                local = std::move(callerScope);
                constantSlot = savedSlot;
                constantUse = outerUse;
            }
            if (!cached->second.value) return fail(constantUse.value_or(at), "type.constant-cycle", "This parametric constant depends on the same instantiation.");
            const auto value = *cached->second.value;
            if (value == deferred) {
                record(file, id).builtin = "comptime-value";
                return deferred;
            }
            if (value == error) return error;
            setConstant(file, id, value);
            record(file, id).constantInstance = cached->second.index;
            record(file, id).builtin = "comptime-value";
            return result.table[value].parts.front();
        }

        inline ID bindingValue(const NameUse& use) {
            if (!use.target.binding) return deferred;
            const auto at = *use.target.binding;
            const Site site{at.file, at.begin};
            const auto* ref = identity(&use);
            if (ref && evaluatingDefault && evaluatingDefault->contains(use.range)) {
                if (const auto found = exposures.find(site); found != exposures.end()) {
                    // Taking an address for a compile-time argument does not read the stored value.
                    for (auto place : found->second)
                        if (place.file == use.range.file && place.begin <= use.range.begin && use.range.end <= place.end) return deferred;
                    defaultReads.emplace_back(evaluatingDefault->expression, site);
                }
            }
            else if (addressExposed(site)) return deferred;
            if (const auto param = valueBinding(&use); result.table[param].form == TypeForm::ValueArgument) return param;
            if (!ref) {
                const auto it = constantsByBinding.find({environment(at).instance, site});
                return it == constantsByBinding.end() ? deferred : it->second;
            }
            const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
            if (!vars || index.cImports.external(*ref)) return deferred;
            const auto declared = declarationType(*ref);
            if (declared.index <= inferred.index || result.table[declared].form == TypeForm::Mutable) return deferred;
            const auto init = vars->declarators[ref->declarator].initializer;
            if (needConstant && global.initialized.insert({ref->file, ref->declaration.index, ref->declarator}).second)
                expression(ref->file, init, {declared, writtenPattern(ref->file, vars->type, declared)});
            const auto value = knownValue(ref->file, init, declared);
            return value != deferred && !needsRelocation(value) ? value : deferred;
        }

        inline ID initializer(FileID file, ExprID id, const InitializerExpr& init, Expected context) {
            const auto expected = context.type;
            const auto at = ast(file).exprs[id.index].source;
            if (init.hole || expected == error) return expected;
            if (valueTypeAt(expected, at) == error) return error;
            const auto& shape = result.table[expected];
            const auto* members = membersOf(expected);
            if (members && !members->complete && shape.parts.empty()) return expected;
            if (members && members->enumeration) {
                if (init.named && init.items.empty() && enumTag(*members) == result.table.primitive("void")) return expected;
                return fail(at, "type.enum-initializer", "Construct an enum with one of its variants.");
            }
            if (!members && shape.form != TypeForm::Array) {
                if (expected == deferred || shape.form == TypeForm::Parameter) return deferred;
                return fail(at, "type.initializer", "An initializer list requires a known compound or array type.");
            }
            if (init.named && !members) return fail(at, "type.array-initializer", "Use a positional initializer for an array.");
            if (!init.named && members && !members->positional)
                return fail(at, "type.positional-initializer", "This type requires named field initializers.");
            std::set<Site> supplied;
            std::vector<std::uint64_t> counts;
            std::uint64_t explicitCount = 0;
            std::optional<std::uint64_t> capacity = members ? std::optional<std::uint64_t>{members->fields.size()} : shape.length;
            for (const auto& item : init.items) {
                if (item.expansion) return deferred;
                std::uint64_t count = item.spread ? 0 : 1;
                if (item.repeat) {
                    if (expression(file, *item.repeat, fixedType(result.table.primitive("usize"))) == error) return error;
                    const auto value = record(file, *item.repeat).constantBits;
                    if (!value && validatingDefault() && pendingConstant(file, *item.repeat)) return deferred;
                    if (!value) return fail(item.at.source, "type.repeat-count", "A repetition count must be compile-time known.");
                    if (!*value) return fail(item.at.source, "type.repeat-count", "A repetition count must be positive.");
                    count = *value;
                }
                if (count > UINT64_MAX - explicitCount) return fail(item.at.source, "type.repeat-count", "The element count does not fit in usize.");
                counts.push_back(count);
                explicitCount += count;
            }
            std::uint64_t position = 0;
            bool expanded = false, bad = false;
            bool known = !members || (members->completeBody && members->destructors.empty());
            std::vector<ID> fields(members ? members->fields.size() : 0, deferred);
            ConstantElements elements;
            ID spreadValue = deferred;
            for (std::size_t i = 0; i < init.items.size(); ++i) {
                const auto& item = init.items[i];
                if (item.spread && item.value) {
                    const auto source = expression(file, *item.value, context);
                    bad |= source == error;
                    spreadValue = knownValue(file, *item.value, expected);
                    known &= spreadValue != deferred;
                    if (!init.named) {
                        if (expanded) return fail(item.at.source, "type.positional-expansion", "Only one expansion can fill a positional initializer.");
                        if (!capacity) capacity = result.table[source].length;
                        if (capacity) {
                            if (*capacity < explicitCount) return fail(item.at.source, "type.initializer-count", "The explicit elements exceed the available positions.");
                            const auto end = position + *capacity - explicitCount;
                            if (!members && spreadValue != deferred) {
                                std::uint64_t start = 0;
                                for (auto [limit, part] : result.table[spreadValue].elements.runs) {
                                    const auto first = std::max(start, position), last = std::min(limit, end);
                                    if (first < last) elements.append(part, last - first);
                                    start = limit;
                                }
                            }
                            position = end;
                        }
                    }
                    expanded = true;
                    continue;
                }
                const auto count = counts[i];
                ID element = members ? deferred : shape.parts.front();
                ID pattern = members ? deferred : elementPattern(context.pattern);
                std::size_t firstField = static_cast<std::size_t>(position);
                if (members) {
                    const SpelledName* field = item.field ? &*item.field : nullptr;
                    if (!field && init.named && item.value) {
                        const auto* name = std::get_if<NameExpr>(&ast(file).exprs[item.value->index].syntax);
                        if (name && name->name) field = &*name->name;
                    }
                    if (!init.named && (position >= members->fields.size() || count > members->fields.size() - position))
                        return fail(item.at.source, "type.initializer-count", "Too many positional field initializers.");
                    for (std::uint64_t n = 0; n < count; ++n) {
                        DeclarationRef ref{};
                        if (!init.named) ref = members->fields[static_cast<std::size_t>(position + n)];
                        else {
                            if (!field) return error;
                            const auto found = members->names.find(field->symbol);
                            if (found == members->names.end() || found->second.kind != "field")
                                return fail(field->at.source, "type.initializer-field", "This type has no field with that name.");
                            ref = *identityOf(found->second);
                            firstField = std::ranges::find_if(members->fields, [&](const auto& f) { return f == ref; }) - members->fields.begin();
                        }
                        const auto& binding = fieldBinding(ref);
                        if (!binding.name) continue;
                        if (!memberVisible(*members, binding.name->symbol, at))
                            return fail(item.at.source, "type.private-field", "This field is private here.");
                        if (!supplied.emplace(ref.file, binding.name->at.source.begin).second)
                            return fail(item.at.source, "type.duplicate-field", "This field already has an initializer.");
                        const auto fieldType = specializeType(expected, declarationType(ref));
                        if (n && fieldType != element) return fail(item.at.source, "type.repeat-type", "Repeated fields must have the same type.");
                        element = fieldType;
                        pattern = specializeType(context.pattern, declarationType(ref));
                        if (item.useDefault && !binding.initializer && !index.cImports.translatedFiles.contains(ref.file))
                            return fail(item.at.source, "type.field-default", "This field has no default value.");
                    }
                }
                if (item.value && expression(file, *item.value, {element, pattern}) == error) bad = true;
                if (known && !bad && !item.useDefault) {
                    ID value = item.value ? knownValue(file, *item.value, element) : deferred;
                    if (!item.value && item.field) {
                        for (const auto& entry : names.at(file).uses)
                            if (entry.node == ASTRef{id} && entry.range.begin == item.field->at.source.begin) {
                                value = bindingValue(entry);
                                if (value != deferred) {
                                    const auto target = result.table.valueType(element);
                                    if (!result.table.accepts(target, result.table[value].parts.front(), false))
                                        return fail(entry.range, "type.mismatch", "The binding has the wrong type for this field.");
                                    value = convertConstant(value, target);
                                }
                                break;
                            }
                    }
                    known = value != deferred;
                    if (known && members) std::fill_n(fields.begin() + firstField, count, value);
                    else if (known) elements.append(value, count);
                }
                position += count;
            }
            if (!members) {
                if (shape.length && position != *shape.length) return fail(closing(at), "type.initializer-count", "The initializer must fill every array element.");
                if (bad) return error;
                const auto array = result.table.wrap(TypeForm::Array, shape.parts.front(), position);
                if (known && elements.size() == position) {
                    SemanticType value{TypeForm::ValueArgument, {}, {array}};
                    value.elements = std::move(elements);
                    record(file, id).constantValue = result.table.intern(std::move(value));
                }
                return array;
            }
            for (auto ref : members->fields) {
                const auto& binding = fieldBinding(ref);
                if (!binding.name || supplied.contains({ref.file, binding.name->at.source.begin}) || result.table[specializeType(expected, declarationType(ref))].name == "void") continue;
                if (expanded && !memberVisible(*members, binding.name->symbol, at))
                    return fail(at, "type.private-field", "Expanding this value would read a private field.");
                if (!expanded && !binding.initializer && !index.cImports.translatedFiles.contains(ref.file))
                    return fail(closing(at), "type.missing-field", "The required field '" + std::string(interner.text(binding.name->symbol)) + "' has no initializer.");
            }
            if (known && !bad) {
                for (std::size_t i = 0; i < fields.size(); ++i) {
                    const auto ref = members->fields[i];
                    const auto& field = fieldBinding(ref);
                    if (fields[i] == deferred && spreadValue != deferred && field.name && !supplied.contains({ref.file, field.name->at.source.begin}))
                        fields[i] = result.table[spreadValue].elements.at(i);
                    if (fields[i] == deferred) fields[i] = fieldDefault(ref, expected, specializeType(expected, declarationType(ref)));
                    if (fields[i] == error) return error;
                    if (fields[i] == deferred) return expected;
                    elements.append(fields[i]);
                }
                SemanticType value{TypeForm::ValueArgument, {}, {expected}};
                value.elements = std::move(elements);
                record(file, id).constantValue = result.table.intern(std::move(value));
            }
            return bad ? error : expected;
        }

        inline ID equalityType(ID value, std::set<ID>& visiting) {
            const auto boolean = result.table.primitive("bool");
            value = result.table.valueType(value);
            const auto& shape = result.table[value];
            if (
                TypeTable::width(shape.name)
                || shape.name == "bool"
                || shape.form == TypeForm::Pointer
                || shape.form == TypeForm::Nullable
                || shape.form == TypeForm::Function
                || shape.form == TypeForm::Closure
            ) return boolean;
            if (shape.form == TypeForm::Array) {
                const auto& element = result.table[shape.parts.front()];
                return TypeTable::width(element.name) || element.name == "bool" ? boolean : error;
            }
            if (value == deferred || shape.form == TypeForm::Parameter || ownOperator(value, "==", 2, 0) || mayHaveTraitMembers(value)) return deferred;
            const auto* members = membersOf(value);
            if (!members || !members->enumeration || result.table[enumTag(*members)].name == "void") return error;
            for (auto parent : visiting)
                if (result.table[parent].declaration == shape.declaration && !hasTypeArgument(parent, value)) return deferred;
            visiting.insert(value);
            ID answer = boolean;
            for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                const auto ref = *identityOf(target);
                if (const auto payload = variantItem(ref).payload) {
                    const auto supports = equalityType(specializeType(value, type(ref.file, *payload)), visiting);
                    if (supports != boolean) answer = supports;
                    if (answer == error) break;
                }
            }
            visiting.erase(value);
            return answer;
        }

        inline std::optional<LayoutMembers> layoutMembers(ID id) {
            const auto* members = membersOf(id);
            if (!members || !members->completeBody) return {};
            LayoutMembers shape;
            if (members->enumeration) {
                if (!result.enums.contains(id)) for (auto ref : members->blocks)
                    checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
                const auto found = result.enums.find(id);
                if (found == result.enums.end()) return {};
                shape.tag = found->second.tag;
                for (const auto& [site, payload] : found->second.payloadTypes) shape.elements.push_back(payload);
            }
            else for (auto field : members->fields) shape.elements.push_back(specializeType(id, declarationType(field)));
            return shape;
        }

        inline bool namesType(FileID file, ExprID expr) {
            const auto* target = use(file, expr);
            if (target && target->target.kind == "reflection" && target->name) {
                const auto item = interner.text(*target->name);
                if (
                    item == "size"
                    || item == "align"
                    || item == "is_array"
                    || item == "is_compound"
                    || item == "len"
                    || item == "index"
                    || item == "dup_auto"
                    || item == "dup_void"
                ) return false;
            }
            return target
                && (
                    target->target.kind == "TypeDecl"
                    || target->target.kind == "EnumDecl"
                    || target->target.kind == "AliasDecl"
                    || target->target.kind == "alias"
                    || target->target.kind == "CKeywordType"
                    || target->target.kind == "TraitDecl"
                    || (target->target.kind == "comptime-parameter" && valueBinding(target) == deferred)
                    || target->target.kind == "reflection"
                    || (target->target.status == NameStatus::Builtin && target->name && detail::isPrimitiveTypeName(interner.text(*target->name)))
                );
        }
        inline void foldComparison(FileID file, ExprID id, ExprID lhs, ExprID rhs, ID common, std::string_view op) {
            const auto& left = record(file, lhs);
            const auto& right = record(file, rhs);
            if (!left.constantBits || !right.constantBits) return;
            const auto a = result.table.convertBits(*left.constantBits, left.type, common);
            const auto b = result.table.convertBits(*right.constantBits, right.type, common);
            const auto& name = result.table[common].name;
            std::partial_ordering order = a <=> b;
            if (name.starts_with('i')) {
                const IntegerValue format{TypeTable::width(name), true};
                order = std::bit_cast<std::int64_t>(format.extend(a)) <=> std::bit_cast<std::int64_t>(format.extend(b));
            }
            else if (name == "f32") order = std::bit_cast<float>(static_cast<std::uint32_t>(a)) <=> std::bit_cast<float>(static_cast<std::uint32_t>(b));
            else if (name == "f64") order = std::bit_cast<double>(a) <=> std::bit_cast<double>(b);
            record(file, id).constantBits = op == "==" ?
                order == 0
                : op == "!=" ?
                    order != 0
                    : op == "<" ?
                        order < 0
                        : op == ">" ?
                            order > 0
                            : op == "<=" ?
                                order <= 0
                                : order >= 0;
        }

        inline ID comparison(FileID file, ExprID id, const ComparisonExpr& test) {
            const auto boolean = result.table.primitive("bool");
            const auto* left = std::get_if<ExprID>(&test.left);
            const auto* right = std::get_if<ExprID>(&test.right);
            const auto typeComparison = [&] {
                const auto a = typeArgument(file, test.left), b = typeArgument(file, test.right);
                auto& checked = record(file, id);
                checked.builtin = "type-comparison";
                if (concreteType(a) && concreteType(b))
                    checked.constantBits = (a == b) == (interner.text(test.operation) == "==");
                return boolean;
            };
            if (!left || !right) return typeComparison();
            if (namesType(file, *left) || namesType(file, *right)) return typeComparison();
            const auto op = interner.text(test.operation);
            const bool equality = op == "==" || op == "!=";
            auto constants = literals(file);
            if (constants.matches(*left) && constants.matches(*right)) return constants.compare(id, *left, *right, op);
            const auto contextual = [&](ExprID expr) {
                const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[ungroup(file, expr).index].syntax);
                return constants.matches(expr) || (literal && interner.text(literal->spelling) == "void");
            };
            const bool leftContext = contextual(*left), rightContext = contextual(*right);
            auto a = leftContext ? deferred : expression(file, *left);
            auto b = rightContext ? deferred : expression(file, *right);
            if (a == error || b == error) return error;
            const auto primary = op == "!=" ? std::string_view{"=="} : op == "<=" || op == ">=" ? op.substr(0, 1) : op;
            if (auto value = operatorExpression(file, id, primary, *left, a, *right, b)) {
                if (*value == error || primary == op || op == "!=") return *value;
                auto& checked = record(file, id);
                const auto order = checked.target;
                const auto orderInstance = checked.instance;
                const auto equal = operatorExpression(file, id, "==", *left, a, *right, b);
                if (equal) {
                    if (*equal == error) return error;
                    checked.equalityOperator = checked.target;
                    checked.equalityInstance = checked.instance;
                }
                else {
                    std::set<ID> visiting;
                    if (a != b || equalityType(a, visiting) != boolean)
                        return fail(ast(file).exprs[id.index].source, "type.comparison", "An inclusive comparison also requires equality.");
                    checked.builtin = "inclusive-comparison";
                }
                checked.target = order;
                checked.instance = orderInstance;
                return boolean;
            }
            if (leftContext) a = expression(file, *left, fixedType(b));
            if (rightContext) b = expression(file, *right, fixedType(a));
            if (a == error || b == error) return error;
            if (a == deferred || b == deferred) return deferred;
            const auto& x = result.table[a];
            const auto& y = result.table[b];
            if (x.name == "^" || y.name == "^") return result.table.primitive("^");
            if (TypeTable::width(x.name) && TypeTable::width(y.name)) {
                if (result.table.accepts(a, b, false)) {
                    finish(file, *right, b, a, false);
                    foldComparison(file, id, *left, *right, a, op);
                    return boolean;
                }
                if (result.table.accepts(b, a, false)) {
                    finish(file, *left, a, b, false);
                    foldComparison(file, id, *left, *right, b, op);
                    return boolean;
                }
            }
            if (
                equality
                && x.form == TypeForm::Array
                && y.form == TypeForm::Array
                && x.parts == y.parts
                && result.table[x.parts.front()].form == TypeForm::Primitive
            ) {
                const auto l = record(file, *left).constantValue, r = record(file, *right).constantValue;
                if (l && r) {
                    const auto& one = result.table[*l].elements;
                    const auto& two = result.table[*r].elements;
                    bool same = one.size() == two.size();
                    const auto& element = result.table[x.parts.front()].name;
                    for (std::size_t i = 0, j = 0; same && i < one.runs.size(); ) {
                        const auto [endA, partA] = one.runs[i];
                        const auto [endB, partB] = two.runs[j];
                        const auto aBits = *result.table[partA].bits, bBits = *result.table[partB].bits;
                        if (element == "f32") same = std::bit_cast<float>(static_cast<std::uint32_t>(aBits)) == std::bit_cast<float>(static_cast<std::uint32_t>(bBits));
                        else if (element == "f64") same = std::bit_cast<double>(aBits) == std::bit_cast<double>(bBits);
                        else same = aBits == bBits;
                        if (endA <= endB) ++i;
                        if (endB <= endA) ++j;
                    }
                    record(file, id).constantBits = same == (op == "==");
                }
                return boolean;
            }
            if (equality && a == b) {
                if (x.name == "bool") {
                    foldComparison(file, id, *left, *right, a, op);
                    return boolean;
                }
                if (x.form == TypeForm::Function || x.form == TypeForm::Closure) return boolean;
                if (const auto* members = membersOf(a); members && members->enumeration) {
                    if (enumTag(*members) != result.table.primitive("void")) {
                        std::set<ID> visiting;
                        const auto supports = equalityType(a, visiting);
                        return supports == error ? fail(ast(file).exprs[id.index].source, "type.comparison", "Each enum payload must support equality.") : supports;
                    }
                    return fail(ast(file).exprs[id.index].source, "type.untagged-equality", "An untagged enum has no equality operator.");
                }
            }
            if (equality && (x.form == TypeForm::Pointer || x.form == TypeForm::Nullable || y.form == TypeForm::Pointer || y.form == TypeForm::Nullable)) {
                if (result.table.accepts(a, b, false)) { finish(file, *right, b, a, false); return boolean; }
                if (result.table.accepts(b, a, false)) { finish(file, *left, a, b, false); return boolean; }
            }
            if (x.form == TypeForm::Parameter || y.form == TypeForm::Parameter) return deferred;
            return fail(ast(file).exprs[id.index].source, "type.comparison", "These operands do not support this comparison.");
        }

        inline ID iteratorType(FileID file, ExprID operand, ID source, bool mutableItem) {
            const auto& shape = result.table[source];
            if (shape.form == TypeForm::Iterator || source == error || source == deferred || shape.name == "^") return source;
            if (shape.form == TypeForm::TraitImplementation)
                return fail(ast(file).exprs[operand.index].source, "type.operator-operand", "A trait implementation object cannot be an iteration operand.");
            if (shape.form != TypeForm::Range && shape.form != TypeForm::InclusiveRange && shape.form != TypeForm::Array && shape.form != TypeForm::Slice) {
                const auto* post = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, operand).index].syntax);
                const bool mut = (post && interner.text(post->operation) == "!") || (mutableItem && category(file, operand) == ValueCategory::Prvalue);
                const auto match = lookupOperator(ast(file).exprs[operand.index].source, source, mut ? "in!" : "in", 1, 0);
                if (match.ambiguous) return fail(ast(file).exprs[operand.index].source, "type.ambiguous-operator", "More than one visible trait supplies this iteration operator.");
                if (match.ref && operatorDecl(*match.ref).result) {
                    record(file, operand).iterationOperator = match.ref;
                    const auto& sig = result.table[operatorSignature(*match.ref, source)];
                    if (!sig.parts.empty()) return sig.parts.front();
                    return specializeType(source, type(match.ref->file, *operatorDecl(*match.ref).result));
                }
            }
            if (
                shape.form != TypeForm::Range
                && shape.form != TypeForm::InclusiveRange
                && shape.form != TypeForm::Array
                && shape.form != TypeForm::Slice
            ) {
                if (shape.form == TypeForm::Nominal || shape.form == TypeForm::Parameter) return deferred;
                return fail(ast(file).exprs[operand.index].source, "type.iterable", "This value does not provide an iterator.");
            }
            auto element = shape.parts.front();
            const auto* marker = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, operand).index].syntax);
            if (
                shape.form != TypeForm::Slice
                && (
                    (marker && interner.text(marker->operation) == "!")
                    || (mutableItem && category(file, operand) == ValueCategory::Prvalue)
                )
            ) element = result.table.wrap(TypeForm::Mutable, element);
            const auto pointer = result.table.wrap(TypeForm::Pointer, element);
            return result.table.intern({TypeForm::Iterator, {}, {pointer, result.table.primitive("void")}});
        }

        inline ID functionValue(FileID file, ExprID id, ID type, ExpressionUse context) {
            auto& checked = record(file, id);
            if (!checked.target || result.table[type].form != TypeForm::Closure || !checked.receiver.empty()) return type;
            const auto target = *checked.target;
            const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(target));
            if (!fn) return type;
            if (fn->contracts && context != ExpressionUse::Callee)
                return fail(ast(file).exprs[id.index].source, "own.contract-callable", "A function with a partial void contract must be called directly.");
            SemanticType value{TypeForm::ValueArgument, {}, {type}};
            value.function = ConstantFunction{target.file, target.declaration.index, false, checked.instance};
            checked.constantValue = result.table.intern(std::move(value));
            return type;
        }

        inline ID infer(FileID file, ExprID id, Expected targetType, ExpressionUse context) {
            const auto expected = targetType.type;
            const auto& node = ast(file).exprs[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorExpr>(syntax)) return error;
            auto constants = literals(file);
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) {
                const auto token = interner.text(literal->spelling);
                const auto kind = literal->tokenKind;
                if (kind == TokenKind::Integer || kind == TokenKind::Float)
                    return constants.number(id, expected, NumericLiteral(token, kind == TokenKind::Float).suffix);
                if (kind == TokenKind::String || kind == TokenKind::Character)
                    return LiteralTyper{result.table, result.diagnostics, node.source, record(file, id)}.quoted(token, kind == TokenKind::Character, expected);
                if (token == "void") {
                    if (result.table[expected].form == TypeForm::Nullable) {
                        record(file, id).constantBits = 0;
                        return expected;
                    }
                    if (expected == deferred) return deferred;
                    return fail(node.source, "type.null-context", "The null value requires a nullable pointer or closure type.");
                }
                if (token == "true" || token == "false") record(file, id).constantBits = token == "true";
                return resolved(use(file, id), false, expected);
            }
            if (const auto* query = std::get_if<TraitQueryExpr>(&syntax)) return traitQuery(file, id, *query, context);
            if (constants.matches(id)) return constants.number(id, expected);
            if (std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<PathExpr>(syntax)) {
                if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.operation && path->segment.operation->conversion)
                    return fail(path->segment.operation->at.source, "type.conversion-path", "Use 'as' to call a conversion operator.");
                if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                    const auto item = interner.text(path->segment.name->symbol);
                    if (item == "index") {
                        const auto field = std::visit([&](auto id) { return use(file, id); }, path->base);
                        if (field && field->target.kind == "field") if (const auto* ref = identity(field)) {
                            const auto it = owners.find({ref->file, ref->declaration.index});
                            if (it != owners.end()) {
                                const auto& fields = index.members.at(it->second).fields;
                                auto pos = std::ranges::find_if(fields, [&](auto field) { return field == *ref; });
                                if (pos != fields.end()) {
                                    record(file, id).constantBits = pos - fields.begin();
                                    return result.table.primitive("usize");
                                }
                            }
                        }
                    }
                    if (item == "len") if (auto ns = reflectionBase(file, path->base, "fields")) {
                        if (auto subject = reflectionBase(file, *ns)) {
                            if (const auto* members = membersOf(reflectionType(file, *subject))) {
                                record(file, id).constantBits = members->fields.size();
                                return result.table.primitive("usize");
                            }
                        }
                    }
                    if (item == "size" || item == "align" || item == "is_array" || item == "is_compound" || item == "len") {
                        if (const auto base = reflectionBase(file, path->base)) {
                            const auto subject = runtimeType(reflectionType(file, *base));
                            if (subject == error || valueTypeAt(subject, node.source) == error) return error;
                            if (!concreteType(subject)) return deferred;
                            const auto& shape = result.table[subject];
                            if (item == "is_compound") {
                                const auto* m = membersOf(subject);
                                record(file, id).constantBits = m && !m->enumeration;
                                return result.table.primitive("bool");
                            }
                            if (item == "is_array") {
                                record(file, id).constantBits = shape.form == TypeForm::Array;
                                return result.table.primitive("bool");
                            }
                            if (item == "len") {
                                if (shape.form != TypeForm::Array) return fail(node.source, "type.array-reflection", "len requires an array type.");
                                record(file, id).constantBits = shape.length;
                                return result.table.primitive("usize");
                            }
                            TargetLayouts layouts(result.table, [&](ID id) { return layoutMembers(id); });
                            try {
                                const auto& layout = layouts.get(subject);
                                record(file, id).constantBits = item == "size" ? layout.size : layout.alignment;
                            } catch (const std::runtime_error&) {
                                record(file, id).layoutType = subject;
                                record(file, id).builtin = item;
                            }
                            return result.table.primitive("usize");
                        }
                    }
                }
                if (auto query = dupQuery(file, id)) {
                    const auto target = typeArgument(file, query->first);
                    if (target == deferred) {
                        if (const auto* e = std::get_if<ExprID>(&query->first)) {
                            const auto* ref = identity(use(file, *e));
                            if (ref && typeParameters.contains({ref->file, ref->declaration.index}) && !typeArguments(file, *e))
                                return fail(node.source, "own.dup-type", "Use a concrete instantiation for this dup query.");
                        }
                        return deferred;
                    }
                    if (target == error) return error;
                    record(file, id).constantBits = duplication(target) == (query->second ? DupMode::Implicit : DupMode::Disabled);
                    return result.table.primitive("bool");
                }
                if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                    const auto* entry = use(file, id);
                    const auto* ref = identity(entry);
                    const auto owner = ref ? owners.find({ref->file, ref->declaration.index}) : owners.end();
                    if (
                        entry
                        && (
                            entry->target.kind == "type-dependent"
                            || (owner != owners.end() && typeParameters.contains(owner->second) && entry->target.kind == "method")
                        )
                    ) {
                        if (auto constructed = variant(file, id, targetType)) return *constructed;
                        return functionValue(file, id, dependentMember(file, id, *path), context);
                    }
                }
                if (const auto ref = parametricConstant(use(file, id))) return constantInstance(file, id, *ref);
                if (const auto* args = typeArguments(file, id)) {
                    const auto* name = use(file, id);
                    if (name && name->target.status == NameStatus::None) return resolved(name, false, deferred);
                    if (name && name->target.kind == "CKeywordType") return appliedType(file, name, *args);
                    return deferred;
                }
                if (const auto* name = std::get_if<NameExpr>(&syntax); name && name->name) {
                    auto word = interner.text(name->name->symbol);
                    if (word == "true" || word == "false") record(file, id).constantBits = word == "true";
                }
                if (auto constructed = variant(file, id, targetType)) return *constructed;
                if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                    if (const auto* base = std::get_if<ExprID>(&path->base)) {
                        const auto* name = std::get_if<NameExpr>(&ast(file).exprs[base->index].syntax);
                        if (name && name->compiler) return fail(node.source, "type.compiler-item", "The compiler does not provide this item.");
                    }
                }
                if (const auto* entry = use(file, id); entry && entry->target.binding) {
                    if (const auto value = valueBinding(entry); value != deferred) {
                        if (result.table[value].form == TypeForm::ValueArgument) setConstant(file, id, value);
                        record(file, id).builtin = "comptime-value";
                        return result.table[value].parts.front();
                    }
                    setConstant(file, id, bindingValue(*entry));
                }
                if (const auto* ref = identity(use(file, id))) {
                    record(file, id).target = *ref;
                    if (const auto* c = index.cImports.external(*ref); c && c->variadic && context != ExpressionUse::Callee)
                        return fail(node.source, "type.c-variadic-value", "A variadic C function can only be called directly. C declaration at " + index.cImports.origins.at({ref->file, ref->declaration.index}).spelling() + ".");
                    if (const auto found = owners.find({ref->file, ref->declaration.index}); found != owners.end()) {
                        const auto& members = index.members.at(found->second);
                        const auto* entry = use(file, id);
                        if (entry && entry->name && !memberVisible(members, *entry->name, node.source))
                            return fail(node.source, "type.private-field", "This member is private here.");
                    }
                }
                return functionValue(file, id, resolved(use(file, id), false, expected), context);
            }
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) {
                const auto value = expression(file, group->expression, targetType, false, context);
                record(file, id).constantBits = record(file, group->expression).constantBits;
                record(file, id).constantValue = record(file, group->expression).constantValue;
                return value;
            }
            if (const auto* call = std::get_if<CallExpr>(&syntax)) return callType(file, id, *call, targetType);
            if (const auto* lambda = std::get_if<LambdaExpr>(&syntax)) {
                auto callable = signature(file, lambda->result, lambda->parameters, TypeForm::Closure);
                if (callable == error || callable == deferred) return callable;
                auto pattern = current ? callablePattern(file, lambda->result, lambda->parameters, callable) : callable;
                if (!lambda->captures.items.empty()) {
                    auto shape = result.table[callable];
                    auto symbolic = result.table[pattern];
                    for (const auto& capture : lambda->captures.items) {
                        auto declared = capture.type ? type(file, *capture.type) : inferred;
                        auto value = deferred;
                        const bool deduced = result.table.valueType(declared) == inferred;
                        auto original = capture.type ? writtenPattern(file, *capture.type, declared) : inferred;
                        if (capture.initializer) {
                            value = expression(file, *capture.initializer, {declared, original});
                            if (deduced) original = expressionPattern(file, *capture.initializer);
                        }
                        else if (capture.name) {
                            const auto& uses = names.at(file).uses;
                            auto it = std::ranges::find_if(uses, [&](const auto& u) { return u.node == ASTRef{id} && u.range.begin == capture.name->at.source.begin; });
                            if (it != uses.end()) {
                                value = resolved(&*it, false, deferred);
                                if (deduced) original = bindingPattern(&*it, value);
                            }
                        }
                        const auto binding = bindingType({deduced ? value : declared, original}, result.table[declared].form == TypeForm::Mutable);
                        shape.captures.push_back(binding.type);
                        symbolic.captures.push_back(binding.pattern);
                        bind(capture.name, binding);
                    }
                    callable = result.table.intern(std::move(shape));
                    pattern = result.table.intern(std::move(symbolic));
                }
                if (current) local.expressionPatterns[{file, id.index}] = pattern;
                const auto& parts = result.table[callable].parts;
                const auto& patterns = result.table[pattern].parts;
                for (std::size_t i = 0; i < lambda->parameters.items.size(); ++i) {
                    const auto& param = lambda->parameters.items[i];
                    const Expected parameter{parts[i + 1], patterns[i + 1]};
                    const bool mut = param.transfer && param.type && result.table[type(file, *param.type)].form == TypeForm::Mutable;
                    bind(param.name, mut ? bindingType(parameter, true) : parameter);
                    for (auto value : param.defaults) checkDefault(file, value, parameter);
                }
                const auto saved = std::exchange(wrapping, false);
                const auto savedReturn = std::exchange(returnType, parts.front());
                auto savedControls = std::exchange(controls, {});
                const auto savedPattern = std::exchange(returnPattern, patterns.front());
                auto* savedDefault = std::exchange(evaluatingDefault, nullptr);
                if (const auto* block = std::get_if<StmtID>(&lambda->body)) statement(file, *block, parts.front());
                else expression(file, std::get<ExprID>(lambda->body), {returnType, returnPattern});
                returnPattern = savedPattern;
                evaluatingDefault = savedDefault;
                wrapping = saved;
                controls = std::move(savedControls);
                returnType = savedReturn;
                if (lambda->captures.items.empty()) {
                    SemanticType function{TypeForm::ValueArgument, {}, {callable}};
                    ConstantFunction target{file, id.index, true};
                    if (current && currentID < result.instances.size() && &result.instances[currentID] == current && current->contains(node.source))
                        target.instance = currentID;
                    function.function = target;
                    record(file, id).constantValue = result.table.intern(std::move(function));
                }
                return callable;
            }
            if (const auto* iteration = std::get_if<IterationExpr>(&syntax)) {
                const auto& wanted = result.table[expected];
                const bool mutableItem = wanted.form == TypeForm::Iterator
                    && result.table[wanted.parts.front()].form == TypeForm::Pointer
                    && result.table[result.table[wanted.parts.front()].parts.front()].form == TypeForm::Mutable;
                return iteratorType(file, iteration->operand, expression(file, iteration->operand), mutableItem);
            }
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax))
                return binaryType(file, id, binary->left, binary->right, interner.text(binary->operation));
            if (const auto* range = std::get_if<RangeExpr>(&syntax)) {
                const auto& shape = result.table[expected];
                const bool contextual = shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange;
                const auto bound = context == ExpressionUse::Index ? expected : contextual ? shape.parts.front() : deferred;
                const auto type = rangeType(file, *range, bound);
                if (range->first && range->last && type.index > inferred.index) {
                    const auto element = result.table[type].parts.front();
                    const auto first = knownValue(file, *range->first, element);
                    const auto last = knownValue(file, *range->last, element);
                    if (first != deferred && last != deferred) {
                        SemanticType value{TypeForm::ValueArgument, {}, {type}};
                        value.elements.append(first);
                        value.elements.append(last);
                        setConstant(file, id, result.table.intern(std::move(value)));
                    }
                }
                return type;
            }
            if (const auto* subscript = std::get_if<IndexExpr>(&syntax)) {
                const auto container = expression(file, subscript->operand, fixedType(deferred), false, ExpressionUse::Projection);
                const auto& shape = result.table[container];
                if (container == error) return error;
                if (shape.form == TypeForm::TraitImplementation)
                    return fail(node.source, "type.operator-operand", "A trait implementation object cannot be indexed.");
                if (shape.form == TypeForm::Nullable) return fail(node.source, "type.nullable-pointer", "Unwrap the nullable pointer before indexing.");
                if (shape.form != TypeForm::Array && shape.form != TypeForm::Slice && shape.form != TypeForm::Pointer) {
                    if (shape.name == "^") return container;
                    if (container == deferred || shape.form == TypeForm::Parameter) return deferred;
                    const auto usize = result.table.primitive("usize");
                    const auto index = expression(file, subscript->index, fixedType(usize), false, ExpressionUse::Index);
                    if (index == error) return error;
                    const auto form = result.table[index].form;
                    if (form == TypeForm::TraitImplementation) return fail(node.source, "type.operator-operand", "A trait implementation object cannot be an index.");
                    const bool slice = subscript->slice || form == TypeForm::Range || form == TypeForm::InclusiveRange;
                    const auto& want = result.table[expected];
                    const bool mut = slice ? want.form == TypeForm::Slice && result.table[want.parts.front()].form == TypeForm::Mutable : context == ExpressionUse::MutablePlace;
                    if (context != ExpressionUse::Projection && !projectionAccess(file, subscript->operand, mut)) return error;
                    const auto name = slice ? (mut ? "[..]!" : "[..]") : (mut ? "[]!" : "[]");
                    auto match = lookupOperator(node.source, container, name, 2, 0);
                    if (!match.ref && !slice && context == ExpressionUse::Projection)
                        match = lookupOperator(node.source, container, "[]!", 2, 0);
                    if (match.ambiguous) return fail(node.source, "type.ambiguous-operator", "More than one visible trait supplies this indexing operator.");
                    if (match.ref) {
                        const auto argument = slice ? result.table.wrap(TypeForm::Range, usize) : usize;
                        const auto sig = selectOperator(file, id, match, container, 0, subscript->index, argument);
                        if (sig == error) return error;
                        const auto& signature = result.table[sig];
                        if (signature.parts.size() != 3) return deferred;
                        const auto& ret = result.table[signature.parts.front()];
                        if (ret.form != (slice ? TypeForm::Slice : TypeForm::Pointer))
                            return fail(node.source, "type.index-result", "An index operator must return a pointer and a slice operator must return a slice.");
                        if (slice) {
                            const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[ungroup(file, subscript->index).index].syntax);
                            auto& checked = record(file, id);
                            checked.rangeType = result.table.wrap(TypeForm::Range, usize);
                            if (range && !range->last) {
                                std::optional<Symbol> len;
                                for (std::size_t i = 0; i < interner.size(); ++i)
                                    if (interner.text(Symbol{i}) == "len") { len = Symbol{i}; break; }
                                if (!len) return fail(node.source, "type.slice-length", "An open slice needs a len() method.");
                                MemberExpr length{subscript->operand, false, {SpelledName{{node.source}, *len}}};
                                const auto sig = memberType(file, id, container, length);
                                if (sig == error) return error;
                                if (checked.receiver != "self" || !checked.target || result.table[sig].parts != std::vector<ID>{usize, container})
                                    return fail(node.source, "type.slice-length", "An open slice needs usize len(self).");
                                checked.sliceLength = checked.target;
                                checked.lengthInstance = checked.instance;
                                checked.instance.reset();
                                checked.receiver = {};
                            }
                        }
                        record(file, id).target = match.ref;
                        record(file, id).instance = match.instance;
                        return slice ? signature.parts.front() : result.table.valueType(ret.parts.front());
                    }
                    if (shape.form == TypeForm::Nominal && membersOf(container) && !membersOf(container)->completeBody) return deferred;
                    return fail(node.source, "type.index", "This value cannot be indexed or sliced.");
                }
                const bool pointer = shape.form == TypeForm::Pointer;
                const auto& want = result.table[expected];
                const bool mutableSlice = want.form == TypeForm::Slice && result.table[want.parts.front()].form == TypeForm::Mutable;
                if (pointer && pointerAccess(container, node.source) == error) return error;
                const auto offset = pointer ? deferred : result.table.primitive("usize");
                const auto key = expression(file, subscript->index, fixedType(offset), false, ExpressionUse::Index);
                if (key == error) return error;
                const auto form = result.table[key].form;
                const bool slice = subscript->slice || form == TypeForm::Range || form == TypeForm::InclusiveRange;
                const bool writeArray = shape.form == TypeForm::Array && (slice ? mutableSlice : context == ExpressionUse::MutablePlace);
                if (context != ExpressionUse::Projection && !projectionAccess(file, subscript->operand, writeArray)) return error;
                auto element = shape.parts.front();
                if (slice) {
                    if (const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[ungroup(file, subscript->index).index].syntax)) {
                        if (pointer && !range->last) return fail(node.source, "type.slice-end", "A pointer slice needs an explicit upper bound.");
                        if (pointer) {
                            for (const auto endpoint : {range->first, range->last}) {
                                if (!endpoint) continue;
                                const auto& checked = record(file, *endpoint);
                                const auto effective = checked.conversions.empty() ? checked.type : checked.conversions.back().target;
                                if (integerType(effective) && !pointerOffset(file, *endpoint, effective)) return error;
                            }
                        }
                        const auto start = range->first ? record(file, *range->first).constantBits : std::optional<std::uint64_t>{0};
                        const auto end = range->last ? record(file, *range->last).constantBits : shape.length;
                        if (!pointer && range->inclusive && end == UINT64_MAX)
                            return fail(node.source, "type.slice-range", "The exclusive upper bound would overflow usize.");
                        if (
                            !pointer
                            && end
                            && (
                                (shape.length && (*end > *shape.length || (range->inclusive && *end == *shape.length)))
                                || (start && *start > *end && (!range->inclusive || *start - *end > 1))
                            )
                        )
                            return fail(node.source, "type.slice-range", "These constant slice bounds are out of range.");
                    }
                    if (shape.form == TypeForm::Array && mutableSlice && mutableStorage(file, subscript->operand))
                        element = result.table.wrap(TypeForm::Mutable, element);
                    return result.table.wrap(TypeForm::Slice, element);
                }
                if (key == deferred) return deferred;
                if (!integerType(key)) return fail(node.source, "type.index", "An index must be an integer.");
                if (pointer && !pointerOffset(file, subscript->index, key)) return error;
                const auto value = record(file, subscript->index).constantBits;
                if (shape.length && value && *value >= *shape.length) return fail(node.source, "type.index-bounds", "The index exceeds the array bounds.");
                if (shape.form == TypeForm::Array && value) {
                    const auto array = record(file, subscript->operand).constantValue;
                    if (array && *value < result.table[*array].elements.size())
                        setConstant(file, id, result.table[*array].elements.at(*value));
                }
                return element;
            }
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                const auto owner = expression(file, member->operand, fixedType(deferred), false, member->dereference ? ExpressionUse::Value : ExpressionUse::Projection);
                const auto part = memberType(file, id, owner, *member);
                if (!member->dereference && context != ExpressionUse::Projection && part != error) {
                    const bool mut = context == ExpressionUse::MutablePlace || record(file, id).receiver == "self!";
                    if (!projectionAccess(file, member->operand, mut)) return error;
                }
                const auto* fields = membersOf(owner);
                const auto value = record(file, member->operand).constantValue;
                const auto target = record(file, id).target;
                const auto form = result.table[owner].form;
                if (value && part != error && member->member.name && (form == TypeForm::Range || form == TypeForm::InclusiveRange)) {
                    const auto word = interner.text(member->member.name->symbol);
                    if (word == "start" || word == "end") setConstant(file, id, result.table[*value].elements.at(word == "end"));
                }
                if (value && target && fields && !fields->enumeration && !member->dereference) {
                    const auto it = std::ranges::find_if(fields->fields, [&](const auto& f) { return f == *target; });
                    if (it != fields->fields.end()) setConstant(file, id, result.table[*value].elements.at(it - fields->fields.begin()));
                }
                return part;
            }
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax)) {
                const auto op = interner.text(postfix->operation);
                const auto value = expression(
                    file,
                    postfix->operand,
                    fixedType(deferred),
                    false,
                    op == "!" || op == "++" || op == "--" ? ExpressionUse::MutablePlace : ExpressionUse::Value
                );
                if (value == error || value == deferred) return value;
                if (op == "!") {
                    if (category(file, postfix->operand) == ValueCategory::Prvalue)
                        return fail(node.source, "type.prvalue-marker", "A prvalue already grants mutable access.");
                    return value;
                }
                const auto& shape = result.table[value];
                if (op == "??") return shape.form == TypeForm::Nullable ? shape.parts.front() : fail(node.source, "type.null-unwrap", "Only nullable values can be unwrapped with ??.");
                if (op == "++" || op == "--") {
                    if (auto selected = operatorExpression(file, id, op, postfix->operand, value)) return *selected;
                    if (shape.form == TypeForm::Nominal) return deferred;
                    if (!TypeTable::width(shape.name) || category(file, postfix->operand) != ValueCategory::Place)
                        return fail(node.source, "type.increment", "Increment and decrement require a numeric place.");
                    return result.table.primitive("void");
                }
                return deferred;
            }
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                const auto op = interner.text(prefix->operation);
                if (op == "dup") return expression(file, prefix->operand, targetType);
                if (op == "&") {
                    auto value = expression(file, prefix->operand);
                    if (value != error && value != deferred && category(file, prefix->operand) != ValueCategory::Place)
                        return fail(node.source, "type.address-place", "Taking an address requires a place.");
                    const auto* post = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, prefix->operand).index].syntax);
                    if (post && interner.text(post->operation) == "!") value = result.table.wrap(TypeForm::Mutable, value);
                    const auto pointer = result.table.wrap(TypeForm::Pointer, value);
                    if (pointer.index > inferred.index) if (auto place = staticPlace(file, prefix->operand)) {
                        SemanticType address{TypeForm::ValueArgument, {}, {pointer}};
                        address.address = std::move(place);
                        record(file, id).constantValue = result.table.intern(std::move(address));
                    }
                    return pointer;
                }
                if (op == "*") {
                    const auto pointer = expression(file, prefix->operand);
                    if (pointer == error || result.table[pointer].name == "^") return pointer;
                    const auto& shape = result.table[pointer];
                    if (shape.form == TypeForm::Nullable) return fail(node.source, "type.nullable-pointer", "Unwrap the pointer before dereferencing it.");
                    if (result.table.pointedTrait(pointer) != deferred)
                        return fail(node.source, "type.trait-dereference", "A trait pointer only supports member access with '->'.");
                    if (shape.form == TypeForm::Pointer) return valueTypeAt(shape.parts.front(), node.source);
                    return pointer == deferred || shape.form == TypeForm::Nominal ? deferred : fail(node.source, "type.dereference", "Dereferencing requires a pointer.");
                }
                if (op == "~") {
                    const bool marker = context == ExpressionUse::Consuming;
                    const auto value = expression(file, prefix->operand);
                    if (value == error) return error;
                    if (category(file, prefix->operand, marker) == ValueCategory::Prvalue)
                        return fail(node.source, "type.void-place", marker ? "The void marker requires a named place." : "Voiding requires a place.");
                    return marker ? value : result.table.primitive("void");
                }
                if (op == "!") {
                    const auto type = expression(file, prefix->operand);
                    if (integerType(type)) {
                        const auto bits = record(file, prefix->operand).constantBits;
                        if (bits) record(file, id).constantBits = ~*bits & IntegerValue{TypeTable::width(result.table[type].name), false}.mask();
                    }
                    const auto& name = result.table[type].name;
                    if (name == "bool") {
                        if (const auto bits = record(file, prefix->operand).constantBits) record(file, id).constantBits = !*bits;
                        return type;
                    }
                    if (type == error) return error;
                    if (result.table[type].form == TypeForm::TraitImplementation || result.table[type].form == TypeForm::Nullable) {
                        if (auto bits = knownCondition(file, prefix->operand)) record(file, id).constantBits = !*bits;
                        return result.table.primitive("bool");
                    }
                    if (TypeTable::width(name) && !name.starts_with('f')) return type;
                    if (auto value = operatorExpression(file, id, op, prefix->operand, type)) return *value;
                    return condition(file, prefix->operand, type);
                }
                if (op == "+" || op == "-") {
                    auto value = expression(file, prefix->operand);
                    const auto& shape = result.table[value];
                    if (value == error) return error;
                    if (auto selected = operatorExpression(file, id, op, prefix->operand, value)) return *selected;
                    if (!TypeTable::width(shape.name)) {
                        if (value == deferred || shape.form == TypeForm::Parameter) return deferred;
                        if (shape.name == "^") return value;
                        return fail(node.source, "type.unary-operator", "This unary operator requires a numeric operand.");
                    }
                    if (op == "-" && shape.name.front() == 'u')
                        return fail(node.source, "type.unsigned-negation", "Unary minus requires a signed integer or floating-point operand.");
                    if (auto bits = record(file, prefix->operand).constantBits; bits && integerType(value)) {
                        IntegerValue integer{TypeTable::width(shape.name), shape.name.starts_with('i')};
                        if (op == "-" && *bits == integer.sign() && !wrapping)
                            return fail(node.source, "type.integer-operation", "This constant negation exceeds its integer range.");
                        record(file, id).constantBits = op == "-" ? (std::uint64_t{0} - *bits) & integer.mask() : *bits;
                    }
                    else if (bits && shape.name.starts_with('f')) {
                        const auto sign = std::uint64_t{1} << (TypeTable::width(shape.name) - 1);
                        record(file, id).constantBits = op == "-" ? *bits ^ sign : *bits;
                    }
                    return value;
                }
                return deferred;
            }
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return conversion(file, id, *cast, expected);
            if (const auto* construct = std::get_if<ConstructionExpr>(&syntax)) {
                auto target = typeArgument(file, construct->constructor);
                const auto value = expression(file, construct->initializer, {target, writtenPattern(file, construct->constructor, target)});
                record(file, id).constantValue = record(file, construct->initializer).constantValue;
                return value;
            }
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) return initializer(file, id, *init, targetType);
            if (const auto* assign = std::get_if<AssignmentExpr>(&syntax)) {
                const auto op = interner.text(assign->operation);
                const auto left = expression(file, assign->left, fixedType(deferred), false, ExpressionUse::MutablePlace);
                if (left == error) return error;
                if (left != deferred && category(file, assign->left) != ValueCategory::Place)
                    return fail(node.source, "type.assignment-place", "The left operand of an assignment must be a place.");
                if (left == deferred) return deferred;
                if (op == "=" || op == ":=") {
                    if (expression(file, assign->right, {left, expressionPattern(file, assign->left)}) == error) return error;
                }
                else {
                    const auto value = binaryType(file, id, assign->left, assign->right, op.substr(0, op.size() - 1), left);
                    record(file, id).constantBits.reset();
                    if (value == error || value == deferred) return value;
                    if (!result.table.accepts(left, value, false))
                        return fail(node.source, "type.mismatch", "The operator result cannot be assigned back to this place.");
                }
                return result.table.primitive("void");
            }
            if (const auto* test = std::get_if<ComparisonExpr>(&syntax)) return comparison(file, id, *test);
            if (const auto* match = std::get_if<MatchExpr>(&syntax)) {
                const auto source = expression(file, match->scrutinee, fixedType(deferred), false, ExpressionUse::Consuming);
                return matchType(file, id, match->body, {source, expressionPattern(file, match->scrutinee)}, targetType, context == ExpressionUse::Discarded, match->label);
            }
            if (const auto* unwrap = std::get_if<UnwrapExpr>(&syntax)) return unwrapType(file, id, *unwrap);
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                // At a generic declaration the condition has no concrete arguments yet.
                // Checking either arm here could diagnose code that all instances discard.
                if (evaluatingDefault && !current && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source)) {
                    evaluatingDefault->pendingCondition = true;
                    return deferred;
                }
                const auto [known, pending] = chooseBranch(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                if (pending) return deferred;
                controls.push_back({ControlKind::Value, branch->label, {id}, targetType});
                if (known) {
                    const auto chosen = *known ? branch->thenBranch : branch->otherwise;
                    const auto actual = branchType(file, chosen, targetType, false, context);
                    if (const auto* expr = std::get_if<ExprID>(&chosen)) {
                        setConstant(file, id, knownValue(file, *expr, actual));
                        record(file, id).selectedBranch = *expr;
                    }
                    finishBranches(file, actual);
                    return actual;
                }
                auto a = branchType(file, branch->thenBranch, targetType, false, context);
                const auto saved = std::exchange(runtimeElseIf, Site{file, bodyRange(file, branch->otherwise).begin});
                auto b = branchType(file, branch->otherwise, targetType, false, context);
                runtimeElseIf = saved;
                const auto common = commonResult(node.source, a, b, expected);
                finishBranches(file, common);
                return common;
            }
            return deferred;
        }

        inline ID commonResult(SourceRange at, ID a, ID b, ID expected) {
            if (a == error || b == error) return error;
            if (a == b || result.table[b].name == "^") return a;
            if (result.table[a].name == "^") return b;
            if (expected != deferred && expected != inferred) return expected;
            if (a == deferred || b == deferred) return deferred;
            if (result.table.accepts(a, b, false)) return a;
            if (result.table.accepts(b, a, false)) return b;
            return fail(at, "type.branch-value", "The branches must produce values of a common type.");
        }

        inline void finishBranches(FileID file, ID common) {
            if (common != deferred && common != inferred && common != error && result.table[common].name != "^") {
                const auto& frame = controls.back();
                for (auto expr : frame.values) {
                    auto& checked = record(file, expr);
                    if (current && checked.type == common && frame.expected.type.index <= inferred.index) {
                        const auto pattern = expressionPattern(file, expr);
                        if (const auto* target = std::get_if<ExprID>(&frame.target.node); target && pattern != common)
                            local.expressionPatterns[{file, target->index}] = pattern;
                    }
                    if (checked.type != error && checked.expected == deferred && checked.type != common)
                        finish(file, expr, checked.type, common, false);
                }
            }
            controls.pop_back();
        }

        inline ID branchType(FileID file, BodySyntax body, Expected expected, bool discarded, ExpressionUse context = ExpressionUse::Value) {
            if (const auto* expr = std::get_if<ExprID>(&body)) {
                if (!discarded) controls.back().values.push_back(*expr);
                const auto use = discarded ? ExpressionUse::Discarded : ExpressionUse::Value;
                return expression(file, *expr, discarded || expected.type == inferred ? fixedType(deferred) : expected, false, context == ExpressionUse::Index ? context : use);
            }
            const auto stmt = std::get<StmtID>(body);
            const auto saved = controls.back();
            controls.back().exits = false;
            controls.back().value = deferred;
            bool normal = statement(file, stmt, returnType);
            const auto branch = controls.back();
            controls.back().value = saved.value;
            controls.back().exits |= saved.exits;
            if (!discarded && normal) return fail(closing(ast(file).stmts[stmt.index].source), "type.branch-value", "A path through this block ends without a value.");
            if (!normal && !branch.exits) return result.table.primitive("^");
            return discarded ? result.table.primitive("void") : branch.value;
        }

        inline const Variant& variantItem(DeclarationRef ref) const {
            return std::get<Variant>(std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax).body.variants[ref.declarator]);
        }

        inline ID matchType(
            FileID file,
            ExprID id,
            const MatchBody& body,
            Expected scrutinee,
            Expected expected,
            bool discarded,
            std::optional<SpelledName> label,
            const std::vector<DeclarationRef>* failures = nullptr
        ) {
            const auto source = scrutinee.type;
            if (source == error || source == deferred || result.table[source].name == "^") return source;
            const auto* members = membersOf(source);
            if (members && (!members->completeBody || !concreteType(source))) return deferred;
            const bool enumeration = members && members->enumeration;
            if ((!integerType(source) && !enumeration) || (enumeration && enumTag(*members) == result.table.primitive("void")))
                return fail(body.at.source, "type.match-source", "Match an integer or a tagged enum.");
            std::set<std::size_t> remaining;
            if (enumeration) for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                if (!failures || std::ranges::any_of(*failures, [&](auto ref) { return ref == *identityOf(target); })) remaining.insert(name.index);
            }
            const auto& name = result.table[source].name;
            const IntegerValue integer{enumeration ? 64 : TypeTable::width(name), !enumeration && name.starts_with('i')};
            IntegerCoverage coverage;
            bool exhaustive = false, valid = true, normal = false;
            ID answer = result.table.primitive("^");
            controls.push_back({discarded ? ControlKind::Statement : ControlKind::Value, label, {id}, expected});
            auto& patterns = record(file, id).patterns;
            patterns.clear();
            for (std::size_t i = 0; i < body.arms.size(); ++i) {
                const auto& arm = body.arms[i];
                if (arm.otherwise) {
                    if (exhaustive) fail(arm.at.source, "type.unreachable-pattern", "Earlier patterns already cover every value.");
                    exhaustive = true;
                }
                ID bound = deferred;
                for (auto pattern : arm.patterns) {
                    const auto& p = ast(file).patterns[pattern.index];
                    const auto* item = std::get_if<OperandPattern>(&p.syntax);
                    if (!item) { valid = false; continue; }
                    auto expr = item->expression;
                    TypedPattern info{pattern, i};
                    if (enumeration) {
                        const auto* call = std::get_if<CallExpr>(&ast(file).exprs[expr.index].syntax);
                        const auto callee = call ? call->callee : expr;
                        const auto* entry = use(file, callee);
                        if (!entry || !entry->name) {
                            if (!std::holds_alternative<GroupExpr>(ast(file).exprs[callee.index].syntax))
                                fail(p.source, "type.variant-pattern", "Use a variant of the matched enum.");
                            valid = false;
                            continue;
                        }
                        const auto found = members->names.find(*entry->name);
                        if (
                            found == members->names.end()
                            || found->second.kind != "variant"
                            || (identity(entry) && *identity(entry) != *identityOf(found->second))
                        ) {
                            fail(p.source, "type.variant-pattern", "Use a variant of the matched enum.");
                            valid = false; continue;
                        }
                        const auto ref = *identityOf(found->second);
                        info.variant = ref;
                        if (failures && std::ranges::none_of(*failures, [&](auto item) { return item == ref; })) {
                            fail(p.source, "type.failure-pattern", "Only failure variants can be matched here.");
                            valid = false; continue;
                        }
                        if (!remaining.erase(entry->name->index)) fail(p.source, "type.unreachable-pattern", "An earlier pattern already handles this variant.");
                        if (call) {
                            const auto& v = variantItem(ref);
                            if (!v.payload) fail(p.source, "type.pattern-payload", "This variant has no payload to bind.");
                            else if (call->arguments.items.size() == 1 && call->arguments.items.front().value) {
                                auto arg = *call->arguments.items.front().value;
                                if (const auto* binding = std::get_if<NameExpr>(&ast(file).exprs[arg.index].syntax); binding && binding->name) {
                                    info.binding = binding->name->at.source;
                                    const auto payload = memberTypes(scrutinee, type(ref.file, *v.payload));
                                    info.payload = payload.type;
                                    if (bound != deferred && bound != info.payload) fail(p.source, "type.pattern-binding", "The alternatives bind different payload types.");
                                    bound = info.payload;
                                    bind(binding->name, payload);
                                }
                            }
                        }
                        exhaustive |= remaining.empty();
                    }
                    else {
                        const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[expr.index].syntax);
                        const auto number = [&](ExprID value) -> std::optional<std::uint64_t> {
                            auto actual = expression(file, value, fixedType(source));
                            if (actual == error) return {};
                            auto bits = record(file, value).constantBits;
                            if (!bits && actual != deferred) fail(p.source, "type.constant-pattern", "An integer pattern must be compile-time known.");
                            if (bits && integer.signedType) *bits ^= integer.sign();
                            return bits;
                        };
                        auto low = range ? (range->first ? number(*range->first) : std::optional<std::uint64_t>{0}) : number(expr);
                        auto high = range ? (range->last ? number(*range->last) : std::optional{integer.mask()}) : low;
                        if (!low || !high) { valid = false; continue; }
                        const bool exclusive = range && range->last && !range->inclusive;
                        if ((exclusive && *high == 0) || !coverage.insert(*low, *high - exclusive))
                            fail(p.source, "type.unreachable-pattern", "This pattern matches no remaining values.");
                        exhaustive |= coverage.covers(0, integer.mask());
                    }
                    patterns.push_back(info);
                }
                auto value = branchType(file, arm.body, expected, discarded);
                if (!discarded) answer = commonResult(arm.at.source, answer, value, expected.type);
                normal |= result.table[value].name != "^";
            }
            finishBranches(file, discarded ? deferred : answer);
            if (!exhaustive && valid) return fail(closing(body.at.source), "type.match-exhaustive", "The match must cover every possible value.");
            return discarded ? result.table.primitive(normal || !exhaustive ? "void" : "^") : answer;
        }

        inline ID unwrapType(FileID file, ExprID id, const UnwrapExpr& unwrap) {
            const auto at = ast(file).exprs[id.index].source;
            const auto source = expression(file, unwrap.operand);
            auto& failures = record(file, id).failures;
            failures.clear();
            const Expected input{source, expressionPattern(file, unwrap.operand)};
            const auto success = successType(at, input, failures);
            const auto payload = success.type;
            if (payload == error || payload == deferred) return payload;
            if (current) local.expressionPatterns[{file, id.index}] = success.pattern;
            const auto& handler = unwrap.handler;
            if (handler.match) {
                if (result.table[source].form == TypeForm::Nullable)
                    return fail(handler.match->arms.empty() ? handler.at.source : handler.match->arms.front().at.source, "type.unwrap-match", "A nullable value has no failure variants to match. Write a block handler after 'else'.");
                if (matchType(file, id, *handler.match, input, success, result.table[payload].name == "void", {}, &failures) == error) return error;
            }
            else if (handler.block) {
                const bool hasPayload = result.table[payload].name != "void";
                controls.push_back({hasPayload ? ControlKind::Value : ControlKind::PayloadlessHandler, {}, {id}, success});
                const bool fallsThrough = statement(file, *handler.block, returnType);
                const auto value = controls.back().value;
                finishBranches(file, payload);
                if (hasPayload && fallsThrough) {
                    const auto name = result.table.spelling(payload);
                    auto message = "Every path through this block handler must leave or supply a " + name + " with 'break value;'.";
                    const auto& block = std::get<BlockStmt>(ast(file).stmts[handler.block->index].syntax);
                    if (block.statements.empty() && result.table[payload].form == TypeForm::Nominal)
                        message += " To use an empty initializer, write '" + name + " {}'.";
                    return fail(closing(handler.at.source), "type.unwrap-block-value", std::move(message));
                }
                if (value == error) return error;
            }
            else if (handler.action) {
                const auto op = interner.text(*handler.action);
                if (op == "return" && handler.value) expression(file, *handler.value, {returnType, returnPattern});
                else if (op == "return" && returnType != deferred && result.table[returnType].name != "void") {
                    if (failures.empty()) {
                        if (result.table[returnType].form != TypeForm::Nullable) return fail(handler.at.source, "type.unwrap-return", "The function cannot forward a null value.");
                    }
                    else {
                        std::vector<DeclarationRef> targets;
                        if (successType(handler.at.source, {returnType, returnPattern}, targets).type == error) return error;
                        for (auto failure : failures) {
                            const auto& v = variantItem(failure);
                            const bool found = std::ranges::any_of(
                                targets,
                                [&](auto ref) {
                                    const auto& target = variantItem(ref);
                                    return v.name
                                        && target.name
                                        && v.name->symbol == target.name->symbol
                                        && v.payload.has_value() == target.payload.has_value()
                                        && (!v.payload || result.table.accepts(type(ref.file, *target.payload), type(failure.file, *v.payload), false));
                                }
                            );
                            if (!found) return fail(handler.at.source, "type.unwrap-return", "The return type has no compatible failure variant.");
                        }
                    }
                }
                else if (op == "break" || op == "continue") record(file, id).exit = checkExit(file, handler.at.source, handler.label, handler.value, op == "continue");
            }
            else if (handler.value && expression(file, *handler.value, success) == error) return error;
            return payload;
        }

        inline ExprID ungroup(FileID file, ExprID id) const {
            while (const auto* group = std::get_if<GroupExpr>(&ast(file).exprs[id.index].syntax)) id = group->expression;
            return id;
        }

        inline ValueCategory category(FileID file, ExprID id, bool namedOnly = false) {
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (record(file, id).traitReceiver && record(file, id).receiver.empty())
                return category(file, *record(file, id).traitReceiver, namedOnly);
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) return category(file, group->expression, namedOnly);
            if (const auto* post = std::get_if<PostfixExpr>(&syntax); post && interner.text(post->operation) == "!") return category(file, post->operand, namedOnly);
            return place(file, id, namedOnly) ? ValueCategory::Place : ValueCategory::Prvalue;
        }

        inline bool place(FileID file, ExprID id, bool marker) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* member = std::get_if<MemberExpr>(&syntax))
                return !record(file, id).receiver.empty() ? false : member->dereference ? !marker : category(file, member->operand, marker) == ValueCategory::Place;
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) return !marker && interner.text(prefix->operation) == "*";
            if (const auto* subscript = std::get_if<IndexExpr>(&syntax)) {
                if (subscript->slice) return false;
                const auto container = result.table[record(file, subscript->operand).type].form;
                if (container != TypeForm::Array && container != TypeForm::Slice && container != TypeForm::Pointer) return true;
                const auto indexForm = result.table[record(file, subscript->index).type].form;
                if (indexForm == TypeForm::Range || indexForm == TypeForm::InclusiveRange) return false;
                return container == TypeForm::Array ? category(file, subscript->operand, marker) == ValueCategory::Place : !marker;
            }
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) return interner.text(literal->spelling) == "self";
            if (!std::holds_alternative<NameExpr>(syntax) && !std::holds_alternative<PathExpr>(syntax)) return false;
            // A bare variant gets its declaration during contextual type checking.
            if (const auto target = record(file, id).target; target && std::holds_alternative<EnumDecl>(syntaxOf(*target))) return false;
            const auto* entry = use(file, id);
            return !entry
                || entry->target.kind == "receiver"
                || (
                    entry->target.status != NameStatus::Builtin
                    && entry->target.kind != "variant"
                    && entry->target.kind != "FunctionDecl"
                    && entry->target.kind != "method"
                );
        }

        inline ExpressionUse parameterUse(const FunctionDecl* fn, std::size_t slot, const SemanticType& signature) const {
            if (signature.transfers[slot]) return ExpressionUse::Consuming;
            if (fn && fn->contracts && fn->parameters.items[slot].name) {
                const auto name = fn->parameters.items[slot].name->symbol;
                for (const auto& item : fn->contracts->items)
                    if (!item.path.empty() && item.path.front().symbol == name) return ExpressionUse::Consuming;
            }
            return ExpressionUse::Value;
        }

        inline const ComptimeArgumentList* typeArguments(FileID file, ExprID id) const {
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* name = std::get_if<NameExpr>(&node); name && name->arguments) return &*name->arguments;
            if (const auto* path = std::get_if<PathExpr>(&node); path && path->segment.arguments) return &*path->segment.arguments;
            if (const auto* member = std::get_if<MemberExpr>(&node); member && member->member.arguments) return &*member->member.arguments;
            return nullptr;
        }

        // Runtime and compile-time argument lists share the positional and named slot rules.
        template<typename Arg, typename Params>
        inline std::optional<std::size_t> argumentSlot(
            const Arg& arg,
            std::size_t position,
            bool named,
            const Params* params,
            std::vector<bool>& supplied,
            std::size_t offset = 0
        ) {
            auto slot = position;
            if (named != arg.name.has_value()) {
                fail(arg.at.source, "type.argument-style", "Use either named or positional arguments throughout this list.");
                return {};
            }
            if (arg.name) {
                if (!params) {
                    fail(arg.name->at.source, "type.argument-name", "This callable has no parameter names.");
                    return {};
                }
                const auto it = std::ranges::find_if(params->items, [&](const auto& p) { return p.name && p.name->symbol == arg.name->symbol; });
                if (it == params->items.end()) {
                    fail(arg.name->at.source, "type.argument-name", "No parameter has this name.");
                    return {};
                }
                slot = static_cast<std::size_t>(it - params->items.begin());
            }
            slot += offset;
            if (slot >= supplied.size()) {
                fail(arg.at.source, "type.argument-count", "The call has too many arguments.");
                return {};
            }
            if (supplied[slot]) {
                fail(arg.at.source, "type.duplicate-argument", "This parameter already has an argument.");
                return {};
            }
            supplied[slot] = true;
            return slot;
        }

        inline bool distribute(const Arguments& args, const Parameters* params, std::size_t count, std::vector<std::size_t>& slots, bool receiver = false) {
            std::vector<bool> supplied(count);
            if (receiver) supplied.front() = true;
            const bool named = !args.items.empty() && args.items.front().name.has_value();
            for (std::size_t i = 0; i < args.items.size(); ++i) {
                const auto& arg = args.items[i];
                const auto slot = argumentSlot(arg, i + static_cast<std::size_t>(receiver), named, params, supplied);
                if (!slot) return false;
                slots.push_back(*slot);
                if (arg.useDefault && (!params || params->items[*slot].defaults.empty())) {
                    fail(arg.at.source, "type.argument-default", "This parameter has no default value.");
                    return false;
                }
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (!supplied[i] && !(params && !params->items[i].defaults.empty())) {
                    fail(args.at.source, "type.argument-count", "The call is missing an argument.");
                    return false;
                }
            }
            return true;
        }

        enum struct ArgumentKind { Typed, Contextual, Quoted, GenericCall };
        enum struct DeductionMode { Final, Independent, WithDefaults };

        inline ArgumentKind argumentKind(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* lit = std::get_if<LiteralExpr>(&node)) {
                if (lit->tokenKind == TokenKind::Character || lit->tokenKind == TokenKind::String) return ArgumentKind::Quoted;
                if (interner.text(lit->spelling) == "void") return ArgumentKind::Contextual;
            }
            if (literals(file).matches(id) || std::holds_alternative<InitializerExpr>(node)) return ArgumentKind::Contextual;
            auto name = id;
            if (const auto* call = std::get_if<CallExpr>(&node)) {
                name = ungroup(file, call->callee);
                if (const auto* entry = use(file, name)) {
                    if (const auto* ref = identity(entry)) {
                        const Site site{ref->file, ref->declaration.index};
                        const auto owner = owners.find(site);
                        if (
                            generics.contains(site)
                            || (entry->target.kind == "variant" && typeParameters.contains(site))
                            || (owner != owners.end() && typeParameters.contains(owner->second))
                        ) return ArgumentKind::GenericCall;
                    }
                }
            }
            if (std::holds_alternative<NameExpr>(ast(file).exprs[name.index].syntax)) {
                const auto* entry = use(file, name);
                if (entry && entry->target.status == NameStatus::None) return ArgumentKind::Contextual;
            }
            return ArgumentKind::Typed;
        }

        inline std::optional<std::size_t> functionInstance(SourceRange site, DeclarationRef ref, const std::vector<ID>& args, ID signature, std::optional<ID> owner) {
            if ((owner && !permittedComponents(*owner, site)) || !permittedComponents(signature, site)) return {};
            const auto& declaration = syntaxOf(ref);
            if (const auto* fn = std::get_if<FunctionDecl>(&declaration)) {
                if (!permits(ref, fn->condition, fn->name, fn->comptimeParameters, args, owner, site)) return {};
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&declaration); op && op->condition) {
                if (!permits(ref, op->condition, {}, op->comptimeParameters, args, owner, site)) return {};
            }
            const auto key = std::make_pair(Site{ref.file, ref.declaration.index}, args);
            auto found = instanceIDs.find(key);
            if (found == instanceIDs.end()) {
                std::optional<std::size_t> parent;
                if (current && currentID < result.instances.size() && current == &result.instances[currentID] && current->contains(site)) parent = currentID;
                std::size_t recursiveDepth = 0;
                for (auto ancestor = parent; ancestor; ancestor = result.instances[*ancestor].parent) {
                    const auto& caller = result.instances[*ancestor];
                    if (caller.source.file == ref.file && caller.declaration == ref.declaration && ++recursiveDepth == 64) {
                        fail(site, "type.instantiation-depth", "This recursive call keeps creating distinct function instantiations.");
                        return {};
                    }
                }
                found = instanceIDs.emplace(key, result.instances.size()).first;
                result.instances.push_back({ast(ref.file).decls[ref.declaration.index].source, ref.declaration, args, signature, parent});
                result.instances.back().owner = owner;
                instanceUses.emplace(found->second, site);
            }
            return found->second;
        }

        inline ID nestedCallType(FileID file, ExprID id, DeductionMode mode) {
            id = ungroup(file, id);
            const auto& call = std::get<CallExpr>(ast(file).exprs[id.index].syntax);
            const auto actual = callType(file, id, call, fixedType(deferred), mode);
            if (actual != deferred) record(file, id).type = actual;
            return actual;
        }

        inline std::optional<ID> explicitArguments(
            FileID file,
            const ComptimeArgumentList& list,
            const ComptimeParameterList& params,
            const GenericFunction& generic,
            std::vector<ID>& types,
            std::vector<bool>& fixed,
            std::optional<ID> owner = {},
            std::optional<ID> trait = {},
            std::vector<const ComptimeArgument*>* pending = nullptr,
            std::vector<ID>* patterns = nullptr
        ) {
            // On a method, only the trailing parameters are named by this list.
            // Keep the outer slots available to substitute dependent value types.
            const auto offset = types.size() - params.items.size();
            std::vector<const ComptimeArgument*> supplied(types.size());
            bool named = false;
            for (std::size_t i = 0; i < list.items.size(); ++i) {
                const auto* arg = std::get_if<ComptimeArgument>(&list.items[i]);
                if (!arg || arg->expansion) return deferred;
                if (!i) named = arg->name.has_value();
                const auto slot = argumentSlot(*arg, i, named, &params, fixed, offset);
                if (!slot) return error;
                if (arg->useDefault) {
                    if (params.items[*slot - offset].defaults.empty())
                        return fail(arg->at.source, "type.argument-default", "This compile-time parameter has no default.");
                }
                else if (arg->value) supplied[*slot] = arg;
            }
            // Named arguments can arrive in any order. Resolve their types in
            // declaration order, after binding the preceding type parameters.
            for (std::size_t i = offset; i < supplied.size(); ++i) {
                if (!supplied[i]) continue;
                const auto& parameter = result.table[generic.parameters[i]];
                if (parameter.form == TypeForm::ValueParameter && substitute(generic, parameter.parts.front(), types) == deferred) {
                    // A call can still deduce a preceding type from runtime
                    // arguments. Other declarations only have defaults left.
                    if (pending) {
                        pending->resize(supplied.size());
                        (*pending)[i] = supplied[i];
                        continue;
                    }
                    for (std::size_t j = 0; j < i; ++j) {
                        if (types[j] != deferred || params.items[j].defaults.empty()) continue;
                        types[j] = defaultArgument(params, generic, types, j, owner, trait);
                        if (types[j] == error) return error;
                    }
                    if (substitute(generic, parameter.parts.front(), types) == deferred)
                        return fail(list.at.source, "type.deduction-missing", "Supply the type of this compile-time argument.");
                }
                types[i] = comptimeArgument(file, *supplied[i]->value, generic, types, i, owner, trait);
                if (types[i] == error || types[i] == deferred) return types[i];
                if (current && patterns && parameter.form == TypeForm::Parameter)
                    (*patterns)[i] = writtenPattern(file, *supplied[i]->value, types[i]);
            }
            return {};
        }

        struct DeductionInput {
            ExprID id;
            ID pattern;
            ArgumentKind kind;
            ExpressionUse use;
            std::optional<ID> actual{};
        };

        struct Deduction {
            const ComptimeParameterList& params;
            const GenericFunction& generic;
            std::vector<ID> types = std::vector<ID>(params.items.size(), deferred);
            std::vector<bool> fixed = std::vector<bool>(types.size());
            std::vector<const ComptimeArgument*> pending{};
            std::vector<DeductionInput> inputs{};
            std::vector<ID> argumentPatterns = std::vector<ID>(types.size(), deferred);
        };

        inline ID deduceSignature(
            FileID file,
            ExprID id,
            Expected expected,
            Deduction& call,
            DeductionMode mode,
            std::optional<ID> ownerPattern,
            std::optional<ID> traitOwner,
            std::optional<ID> trait,
            ArgumentFailure* rejected = nullptr
        ) {
            auto& [params, generic, types, fixed, pending, inputs, argumentPatterns] = call;
            const auto& patterns = result.table[generic.signature].parts;
            // A parameter of the callee can be deduced from a concrete argument
            // even in a generic caller. Keep the caller's parameters symbolic.
            const auto contextual = [&](ID pattern, ID actual) -> Expected {
                if (!current || actual.index <= inferred.index) return fixedType(actual);
                auto arguments = types;
                for (std::size_t i = 0; i < arguments.size(); ++i)
                    if (argumentPatterns[i] != deferred) arguments[i] = argumentPatterns[i];
                return {actual, substitute(generic, pattern, arguments)};
            };
            const auto deduce = [&](const DeductionInput& input, ID actual, const std::vector<bool>& locked) -> std::optional<ID> {
                if (actual == error) return error;
                const auto match = generic.match(result.table, input.pattern, actual, types, locked);
                if (match == GenericFunction::Match::Success) {
                    if (current && input.use != ExpressionUse::Index)
                        generic.match(result.table, input.pattern, expressionPattern(file, input.id), argumentPatterns, locked);
                    return {};
                }
                const auto at = ast(file).exprs[input.id.index].source;
                if (match == GenericFunction::Match::Conflict)
                    return fail(at, "type.deduction-conflict", "The arguments deduce different types for the same type parameter.");
                // A binary operator's other operand is already typed. A shape
                // mismatch rules out this form, leaving the opposite form viable.
                if (input.actual && input.use != ExpressionUse::Index) return deferred;
                return fail(at, "type.mismatch", "Expected " + result.table.spelling(input.pattern) + ", got " + result.table.spelling(actual) + ".");
            };
            const auto resolveArgument = [&](std::size_t slot) {
                const auto owner = ownerPattern ? substitute(generic, *ownerPattern, types) : deferred;
                const auto bound = concreteType(owner) ? std::optional{owner} : traitOwner;
                if (!pending.empty() && pending[slot])
                    return comptimeArgument(file, *pending[slot]->value, generic, types, slot, bound, trait);
                return defaultArgument(params, generic, types, slot, bound, trait);
            };
            const auto explicitTypes = types;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Typed) continue;
                const auto context = substitute(generic, input.pattern, explicitTypes);
                const auto actual = input.actual ? *input.actual : expression(file, input.id, contextual(input.pattern, context), true, input.use);
                if (auto issue = deduce(input, actual, fixed)) return *issue;
                input.actual = actual;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall) continue;
                const auto actual = nestedCallType(file, input.id, DeductionMode::Independent);
                if (actual == deferred) continue;
                if (auto issue = deduce(input, actual, fixed)) return *issue;
                input.actual = actual;
            }
            if (mode == DeductionMode::Independent && std::ranges::find(types, deferred) != types.end()) return deferred;
            auto locked = fixed;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            if (expected.type != inferred && expected.type != deferred) {
                const auto match = generic.match(result.table, result.table.valueType(patterns.front()), expected.type, types, locked, true);
                if (current) generic.match(result.table, result.table.valueType(patterns.front()), expected.pattern, argumentPatterns, locked, true);
                if (match == GenericFunction::Match::Conflict)
                    return fail(ast(file).exprs[id.index].source, "type.deduction-conflict", "The expected return type gives conflicting type arguments.");
            }
            // Explicit auto selects a default even when the call has another source of type information.
            for (std::size_t i = 0; i < types.size(); ++i) {
                if (types[i] != deferred) continue;
                if (!fixed[i]) break;
                types[i] = resolveArgument(i);
                if (types[i] == error) return error;
            }
            const auto contextualTypes = types;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Quoted || substitute(generic, input.pattern, contextualTypes) != deferred) continue;
                const auto actual = expression(file, input.id);
                if (auto issue = deduce(input, actual, locked)) return *issue;
                if (substitute(generic, input.pattern, types) == actual) input.actual = actual;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall || input.actual || substitute(generic, input.pattern, types) != deferred) continue;
                // With no outer context, an inner call may still have a natural string type or a default of its own.
                const auto actual = nestedCallType(file, input.id, DeductionMode::WithDefaults);
                if (actual == deferred) continue;
                if (auto issue = deduce(input, actual, locked)) return *issue;
                input.actual = actual;
            }
            for (std::size_t i = 0; i < types.size(); ++i) {
                if (types[i] == deferred) types[i] = resolveArgument(i);
                else if (!fixed[i] && result.table[types[i]].form == TypeForm::ValueArgument && !concreteType(types[i])) {
                    // An array may have deduced N before its declared type U.
                    types[i] = substitute(generic, types[i], types);
                    const auto& length = result.table[types[i]];
                    if (length.bits) {
                        const auto type = length.parts.front();
                        if (concreteType(type) && !valueParameterType(type))
                            return fail(ast(file).exprs[id.index].source, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
                        const auto width = TypeTable::width(result.table[type].name);
                        if (width && width < 64 && (*length.bits >> width))
                            return fail(ast(file).exprs[id.index].source, "type.array-length", "The array length does not fit the parameter type.");
                    }
                }
                if (types[i] == error) return error;
                if (
                    types[i] == deferred
                    && (
                        mode != DeductionMode::Final
                        || (
                            validatingDefault()
                            && std::ranges::any_of(inputs, [](const DeductionInput& input) { return input.actual == deferred; })
                        )
                    )
                ) return deferred;
                if (types[i] == deferred) return argumentFailure(ast(file).exprs[id.index].source, {&params.items[i]}, rejected);
            }
            const auto signature = substitute(generic, generic.signature, types);
            bool valid = true;
            for (const auto& input : inputs) {
                if (input.use == ExpressionUse::Index && input.actual) continue; // Already converted to usize or a range.
                const auto want = substitute(generic, input.pattern, types);
                const auto actual = input.actual ? finish(file, input.id, *input.actual, want, true) : expression(file, input.id, contextual(input.pattern, want), true, input.use);
                if (actual == error) valid = false;
            }
            if (valid && current && signature.index > inferred.index && !patterns.empty()) {
                // A qualified operator is the callee here, so its entire signature is needed.
                const auto& syntax = ast(file).exprs[id.index].syntax;
                auto pattern = std::holds_alternative<PathExpr>(syntax) ?
                    contextual(generic.signature, signature).pattern :
                    contextual(patterns.front(), result.table[signature].parts.front()).pattern;
                if (std::holds_alternative<IndexExpr>(syntax) && result.table[pattern].form == TypeForm::Pointer)
                    pattern = elementPattern(pattern);
                local.expressionPatterns[{file, id.index}] = pattern;
            }
            return valid ? signature : error;
        }

        inline ID genericCall(
            FileID file,
            ExprID id,
            const CallExpr& call,
            Expected expected,
            DeclarationRef ref,
            const FunctionDecl& fn,
            const ComptimeParameterList& params,
            const GenericFunction& generic,
            DeductionMode mode,
            std::optional<ID> ownerPattern = {},
            ID explicitOwner = deferred,
            std::string_view receiver = {}
        ) {
            if (generic.signature.index <= inferred.index) return generic.signature;
            const auto callee = ungroup(file, call.callee);
            Deduction deduction{params, generic};
            auto& types = deduction.types;
            if (explicitOwner != deferred) {
                if (explicitOwner == error) return error;
                const auto& bound = result.table[explicitOwner].parts;
                if (bound.size() > types.size()) return deferred;
                std::copy(bound.begin(), bound.end(), types.begin());
                std::fill_n(deduction.fixed.begin(), bound.size(), true);
                if (current) {
                    const auto owner = receiverPattern(file, callee, explicitOwner);
                    const auto& arguments = result.table[owner].parts;
                    if (arguments.size() == bound.size()) std::copy(arguments.begin(), arguments.end(), deduction.argumentPatterns.begin());
                }
            }
            if (const auto* list = typeArguments(file, callee)) {
                if (!fn.comptimeParameters) return fail(list->at.source, "type.argument-count", "This member takes no compile-time arguments.");
                const auto& method = record(file, callee);
                const auto owner = explicitOwner == deferred ? method.traitOwner : std::optional{explicitOwner};
                if (auto issue = explicitArguments(file, *list, *fn.comptimeParameters, generic, types, deduction.fixed, owner, method.trait, &deduction.pending, &deduction.argumentPatterns)) return *issue;
            }

            std::vector<std::size_t> slots;
            if (!distribute(call.arguments, &fn.parameters, fn.parameters.items.size(), slots, !receiver.empty())) return error;
            record(file, id).argumentSlots = slots;
            const auto& patterns = result.table[generic.signature].parts;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                if (const auto value = call.arguments.items[i].value)
                    deduction.inputs.push_back({
                        *value,
                        result.table.valueType(patterns[slots[i] + 1]),
                        argumentKind(file, *value),
                        parameterUse(&fn, slots[i], result.table[generic.signature])
                    });
            }
            const auto& selection = record(file, callee);
            const auto signature = deduceSignature(file, id, expected, deduction, mode, ownerPattern, selection.traitOwner, selection.trait);
            if (signature.index <= inferred.index) return signature;
            std::optional<ID> owner;
            if (ownerPattern) owner = substitute(generic, *ownerPattern, types);
            const auto source = ast(file).exprs[id.index].source;
            if (current && current->defaultMethod) {
                if (!requirements(params, types, source, owner ? owner : selection.traitOwner, selection.trait)) return error;
                if (validatingDefault()) return result.table[signature].parts.front();
                for (auto& argument : types) argument = runtimeType(argument);
                if (owner) owner = runtimeType(*owner);
            }
            std::optional<std::size_t> instance;
            const auto traitReceiver = selection.traitReceiver;
            TypedExpression calleeInfo{signature};
            if (selection.traitOwner && selection.trait) {
                const auto concrete = runtimeType(*selection.traitOwner);
                const auto* impl = implementation(concrete, runtimeType(*selection.trait));
                if (!impl) return deferred;
                if (!requirements(params, types, source, concrete, impl->identity)) return error;
                calleeInfo.traitDeclaration = ref;
                if (traitSignature(ref, concrete, impl->identity, types, &calleeInfo) == error) return error;
                const auto method = traitMethod(concrete, *impl, ref, source, types);
                if (!method) return error;
                instance = method->instance;
                ref = method->declaration;
            }
            else instance = functionInstance(source, ref, types, runtimeType(signature), owner);
            if (!instance) return error;
            calleeInfo.instance = instance;
            record(file, call.callee) = std::move(calleeInfo);
            record(file, call.callee).target = ref;
            record(file, call.callee).receiver = receiver;
            record(file, call.callee).traitReceiver = traitReceiver;
            record(file, id).receiver = receiver;
            record(file, call.callee).category = ValueCategory::Prvalue;
            record(file, id).target = ref;
            record(file, id).instance = instance;
            return result.table[signature].parts.front();
        }

        inline bool cCompatible(ID id) const {
            const auto& shape = result.table[result.table.valueType(id)];
            if (shape.form == TypeForm::Nullable) return cCompatible(shape.parts.front());
            if (shape.form == TypeForm::Pointer) return result.table.pointedTrait(id) == deferred;
            if (shape.form == TypeForm::Nominal)
                return shape.declaration && index.cImports.translatedFiles.contains(shape.declaration->first) && !incompleteCType(id);
            if (shape.form == TypeForm::Closure) {
                const auto& returns = result.table[shape.parts.front()];
                if (returns.name != "void" && returns.name != "^" && !cCompatible(shape.parts.front())) return false;
                return shape.captures.empty()
                    && std::ranges::all_of(shape.transfers, [](bool transfer) { return transfer; })
                    && std::all_of(shape.parts.begin() + 1, shape.parts.end(), [&](ID part) { return cCompatible(part); });
            }
            return shape.form == TypeForm::Primitive && (TypeTable::width(shape.name) || shape.name == "bool" || shape.name == "f32" || shape.name == "f64");
        }

        inline ID cArgument(FileID file, ExprID id, ID expected, bool variadic) {
            const auto& node = ast(file).exprs[id.index];
            ID actual;
            if (index.files.at(file)->hasError(node.source)) actual = error;
            else if (auto* group = std::get_if<GroupExpr>(&node.syntax)) {
                actual = cArgument(file, group->expression, expected, variadic);
                record(file, id).constantBits = record(file, group->expression).constantBits;
            }
            else if (variadic && literals(file).matches(id)) actual = literals(file).variadicNumber(id);
            else actual = result.table.valueType(infer(file, id, fixedType(expected), ExpressionUse::Consuming));
            if (actual != error && childDiverges(file, node.syntax)) actual = result.table.primitive("^");
            finish(file, id, actual, deferred, true);
            record(file, id).expected = expected;
            return actual;
        }

        inline ID cCall(FileID file, const CallExpr& call, DeclarationRef ref, const SemanticType& signature) {
            const auto& arguments = call.arguments.items;
            const auto count = signature.parts.size() - 1;
            const auto& at = index.cImports.origins.at({ref.file, ref.declaration.index});
            const auto problem = [&](SourceRange site, std::string code, std::string message) {
                return fail(site, std::move(code), std::move(message) + " C declaration at " + at.spelling() + ".");
            };
            if (arguments.size() < count || (!index.cImports.external(ref)->variadic && arguments.size() != count))
                return problem(call.arguments.at.source, "type.argument-count", "Wrong number of arguments for this C function.");
            bool valid = true;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                if (arg.name || arg.useDefault || !arg.value)
                    return problem(arg.at.source, "type.c-argument", "A C function requires explicit positional arguments.");
                const auto expr = *arg.value;
                const auto want = i < count ? signature.parts[i + 1] : deferred;
                const auto actual = cArgument(file, expr, want, i >= count);
                if (actual == error) {
                    valid = false;
                    continue;
                }
                if (actual == deferred || result.table[actual].name == "^") continue;
                auto outer = [&](ID t) -> const SemanticType& {
                    return result.table[result.table[t].form == TypeForm::Nullable ? result.table[t].parts.front() : t];
                };
                if (i < count) {
                    if (!result.table.sameCType(actual, want)) {
                        problem(arg.at.source, "type.c-argument", "Expected " + result.table.spelling(want) + ", got " + result.table.spelling(actual) + ".");
                        valid = false;
                    }
                    else if (outer(want).form == TypeForm::Pointer && result.table[outer(want).parts.front()].form == TypeForm::Mutable && result.table[outer(actual).parts.front()].form != TypeForm::Mutable) {
                        problem(arg.at.source, "type.c-pointee", "This C parameter requires a pointer to a mutable object.");
                        valid = false;
                    }
                }
                else {
                    const auto& shape = result.table[actual];
                    if (!cCompatible(actual) || (shape.form == TypeForm::Primitive && shape.name != "f64" && (shape.name == "f32" || TypeTable::width(shape.name) < 32))) {
                        problem(arg.at.source, "type.c-variadic-argument", "A variadic C argument must already have its promoted C type.");
                        valid = false;
                    }
                }
            }
            return valid ? signature.parts.front() : error;
        }

        inline ID qualifiedOperator(FileID file, ExprID callee, const PathExpr& path, const Arguments& args) {
            const auto& operation = *path.segment.operation;
            const auto name = interner.text(*operation.spelling);
            const auto* explicitArgs = path.segment.arguments ? &*path.segment.arguments : nullptr;
            auto owner = pathOwner(file, callee, path);
            if (owner == deferred || owner == error) return owner;
            std::optional<ID> trait;
            if (const auto& query = result.table[owner]; query.form == TypeForm::TraitImplementation) {
                owner = query.parts.front();
                trait = query.parts[1];
            }
            if (!trait && name == "if" && args.items.size() == 1 && (result.table[owner].name == "bool" || result.table[owner].form == TypeForm::Nullable)) {
                if (explicitArgs) return fail(explicitArgs->at.source, "type.argument-count", "This operator has no compile-time parameters.");
                record(file, callee).builtin = "condition";
                return finish(file, callee, callableType({TypeForm::Closure, {}, {result.table.primitive("bool"), owner}, {false}}), deferred, false);
            }
            ArgumentFailure rejected;
            for (std::size_t receiver = 0; receiver < args.items.size(); ++receiver) {
                auto match = trait ?
                    lookupOperator(ast(file).exprs[callee.index].source, owner, name, args.items.size(), receiver, trait)
                    : OperatorMatch{ownOperator(owner, name, args.items.size(), receiver)};
                if (!match.ref) continue;
                // Reject the wrong receiver position before instantiating a generic operator body.
                if (const auto self = args.items[receiver].value) {
                    if (literals(file).matches(*self)) {
                        if (result.table[owner].form != TypeForm::Primitive) continue;
                    }
                    else {
                        const auto actual = expression(file, *self);
                        if (actual == error) return error;
                        if (!result.table.accepts(owner, actual, false)) continue;
                    }
                }
                const auto operand = args.items.size() == 2 ? args.items[receiver ? 0 : 1].value : std::nullopt;
                const auto requirement = trait && explicitArgs ? match.ref : std::nullopt;
                const auto sig = selectOperator(file, callee, match, owner, receiver, operand, deferred, &rejected, explicitArgs);
                if (sig == deferred && rejected.parameter) continue;
                if (sig == deferred || sig == error) return sig;
                const auto ref = match.ref;
                bool accepts = true;
                for (std::size_t i = 0; i < args.items.size(); ++i) {
                    if (i == receiver || !args.items[i].value || literals(file).matches(*args.items[i].value)) continue;
                    const auto actual = expression(file, *args.items[i].value);
                    accepts &= result.table.accepts(result.table[sig].parts[i + 1], actual, false);
                }
                if (!accepts) continue;
                record(file, callee).target = ref;
                record(file, callee).traitDeclaration = requirement;
                const auto instance = result.operatorInstances.find({ref->file, ref->declaration.index, owner});
                if (match.instance) record(file, callee).instance = match.instance;
                else if (instance != result.operatorInstances.end()) record(file, callee).instance = instance->second;
                return finish(file, callee, sig, deferred, false);
            }
            const auto at = ast(file).exprs[callee.index].source;
            if (rejected.parameter) return argumentFailure(at, rejected);
            if (trait) return fail(at, "type.qualified-operator", "This trait implementation has no matching operator form.");
            if (const auto* members = membersOf(owner)) {
                if (std::ranges::any_of(members->operators, [&](auto ref) { return operatorDecl(ref).operation.spelling == operation.spelling; }))
                    return fail(at, "type.qualified-operator", "This type has no matching operator form.");
                if (!members->completeBody) return deferred;
            }
            if (!concreteType(owner)) return deferred;
            return fail(operation.at.source, "resolve.type-member", "The type has no operator named 'op" + std::string(name) + "'.");
        }

        inline ID genericMemberCall(
            FileID file,
            ExprID id,
            const CallExpr& call,
            Expected expected,
            DeclarationRef ref,
            const FunctionDecl& fn,
            Site site,
            ID explicitOwner,
            DeductionMode mode,
            std::string_view receiver = {}
        ) {
            const auto& node = ast(site.first).decls[site.second].syntax;
            const auto* rec = std::get_if<TypeDecl>(&node);
            const auto& name = rec ? rec->name : std::get<EnumDecl>(node).name;
            if (!name) return deferred;
            const auto& ownerList = rec ? rec->parameters : std::get<EnumDecl>(node).parameters;
            auto owner = nominal({site.first, DeclID{site.second}}, *name);
            GenericFunction pattern;
            ComptimeParameterList params{};
            if (ownerList) {
                const auto found = typeParameters.find(site);
                if (found == typeParameters.end()) return deferred;
                params = *ownerList;
                pattern = found->second;
                auto shape = result.table[owner];
                shape.parts = pattern.parameters;
                owner = result.table.intern(std::move(shape));
            }
            if (fn.comptimeParameters) {
                const auto own = generics.find({ref.file, ref.declaration.index});
                if (own == generics.end()) return deferred;
                params.items.insert(params.items.end(), fn.comptimeParameters->items.begin(), fn.comptimeParameters->items.end());
                pattern.parameters.insert(pattern.parameters.end(), own->second.parameters.begin(), own->second.parameters.end());
            }
            auto* caller = std::exchange(current, nullptr);
            pattern.signature = signature(ref.file, fn.result, fn.parameters, TypeForm::Closure, owner);
            current = caller;
            return genericCall(file, id, call, expected, ref, fn, params, pattern, mode, owner, explicitOwner, receiver);
        }

        // The shipped string writers can already handle text and decimal integers.
        // Keep this narrow lowering separate from general parameter-pack deduction.
        inline std::optional<ID> printCall(FileID file, ExprID id, const CallExpr& call, DeclarationRef ref, const FunctionDecl& fn) {
            if (!index.cImports.standardScope.contains(ref.file) || !fn.name || call.arguments.items.size() != 1) return {};
            const auto& arg = call.arguments.items.front();
            if (!arg.value || arg.name || typeArguments(file, call.callee)) return {};
            const auto* format = std::get_if<FormatExpr>(&ast(file).exprs[arg.value->index].syntax);
            if (!format) return {};
            const auto name = interner.text(fn.name->symbol);
            if (name != "print" && name != "println" && name != "eprint" && name != "eprintln") return {};
            const auto& module = index.graph.modules[index.graph.files.at(ref.file).module.index];
            const auto writer = [&](std::string_view word) -> std::optional<DeclarationRef> {
                for (const auto& [symbol, binding] : module.names)
                    if (interner.text(symbol) == word)
                        if (const auto* target = std::get_if<DeclarationRef>(&binding); target && target->file == ref.file) return *target;
                return {};
            };
            auto& checked = record(file, id);
            checked.errorStream = name.starts_with('e');
            const auto text = writer(checked.errorStream ? "eprint" : "print");
            if (!text || !writer("writeUnsigned") || !writer("writeSigned")) return {};
            const auto slice = result.table.wrap(TypeForm::Slice, result.table.primitive("u8"));
            const auto raw = interner.text(format->opening).contains('r');
            checked.printParts.clear();
            for (const auto& piece : format->pieces) {
                if (const auto* literal = std::get_if<FormatText>(&piece)) {
                    const auto target = &piece == &format->pieces.back() ? ref : *text;
                    const auto spelling = interner.text(literal->spelling);
                    std::string token = raw ? "r\"" : "\"";
                    for (std::size_t i = 0; i < spelling.size(); ++i) {
                        token += spelling[i];
                        if ((spelling[i] == '{' || spelling[i] == '}') && i + 1 < spelling.size() && spelling[i + 1] == spelling[i]) ++i;
                    }
                    token += '"';
                    TypedExpression value;
                    if (LiteralTyper{result.table, result.diagnostics, literal->at.source, value}.quoted(token, false, slice) == error) return error;
                    checked.printParts.push_back({target, declarationType(target), {}, std::move(*value.stringUnits)});
                }
                else {
                    const auto expr = std::get<Interpolation>(piece).expression;
                    const auto actual = expression(file, expr);
                    if (actual == error) return error;
                    auto target = *text;
                    if (integerType(actual)) target = *writer(result.table[actual].name.starts_with('i') ? "writeSigned" : "writeUnsigned");
                    else if (!result.table.accepts(slice, actual, false) || actual == deferred) {
                        checked.printParts.clear();
                        return deferred;
                    }
                    checked.printParts.push_back({target, declarationType(target), expr});
                }
            }
            return result.table.primitive("void");
        }

        inline ID callType(FileID file, ExprID id, const CallExpr& call, Expected expected, DeductionMode mode = DeductionMode::Final) {
            if (pathBase && pathBase->file == file) {
                const auto at = ast(file).exprs[id.index].source;
                if (pathBase->begin <= at.begin && at.end <= pathBase->end && pathWarnings.emplace(file, pathBase->begin).second)
                    result.diagnostics.push_back({"type.unevaluated-path", "A path uses only the static type. This call is never evaluated.", at, {}, DiagnosticSeverity::Warning});
            }
            const auto calleeID = ungroup(file, call.callee);
            const auto* entry = use(file, calleeID);
            if (
                const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax);
                path
                && path->segment.name
                && interner.text(path->segment.name->symbol) == "tag_of"
            ) {
                if (const auto base = reflectionBase(file, path->base, "enum")) {
                    const auto owner = reflectionType(file, *base);
                    if (!concreteType(owner)) return deferred;
                    const auto* members = membersOf(owner);
                    if (!members || !members->enumeration) return fail(path->segment.name->at.source, "type.enum-reflection", "tag_of requires a tagged enum.");
                    if (!result.enums.contains(owner)) for (auto ref : members->blocks)
                        checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), owner);
                    if (!result.enums.contains(owner)) return deferred;
                    const auto& layout = result.enums.at(owner);
                    if (result.table[layout.tag].name == "void") return fail(path->segment.name->at.source, "type.enum-reflection", "This enum has no tag.");
                    if (call.arguments.items.size() != 1 || !call.arguments.items.front().value)
                        return fail(call.arguments.at.source, "type.argument-count", "tag_of takes one enum value.");
                    const auto arg = *call.arguments.items.front().value;
                    if (expression(file, arg, {owner, writtenPattern(file, *base, owner)}, true) == error) return error;
                    const auto& value = result.table[knownValue(file, arg, owner)];
                    if (value.variant) for (const auto& [ref, tag] : layout.discriminants)
                        if (*value.variant == Key{ref.file, ref.declaration.index, ref.declarator}) record(file, id).constantBits = tag;
                    record(file, id).builtin = "enum-tag";
                    return layout.tag;
                }
            }
            if (
                const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax);
                path
                && path->segment.name
                && interner.text(path->segment.name->symbol) == "wrapping"
            ) {
                const auto* base = std::get_if<ExprID>(&path->base);
                const auto* name = base ? std::get_if<NameExpr>(&ast(file).exprs[base->index].syntax) : nullptr;
                if (name && name->compiler && name->name && interner.text(name->name->symbol) == "#arith") {
                    if (call.arguments.items.size() != 1 || !call.arguments.items.front().value)
                        return fail(call.arguments.at.source, "type.argument-count", "Wrapping takes one expression.");
                    const auto saved = std::exchange(wrapping, true);
                    const auto expr = *call.arguments.items.front().value;
                    auto value = expression(file, expr, expected);
                    wrapping = saved;
                    record(file, id).constantBits = record(file, expr).constantBits;
                    record(file, id).builtin = "wrapping";
                    return value;
                }
            }
            if (const auto constructed = variant(file, calleeID, expected, &call.arguments, mode != DeductionMode::Independent)) {
                record(file, call.callee).category = ValueCategory::Prvalue;
                record(file, call.callee).type = *constructed;
                record(file, call.callee).expected = expected.type;
                record(file, id).target = record(file, calleeID).target;
                record(file, id).constantValue = record(file, calleeID).constantValue;
                if (current) local.expressionPatterns[{file, id.index}] = expressionPattern(file, calleeID);
                return *constructed;
            }
            if (std::ranges::any_of(call.arguments.items, [](const Argument& a) { return a.expansion; })) return deferred;
            const FunctionDecl* function = nullptr;
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                if (const auto* fn = std::get_if<FunctionDecl>(&decl)) {
                    if (const auto printed = printCall(file, id, call, *ref, *fn)) return *printed;
                    const auto generic = generics.find({ref->file, ref->declaration.index});
                    if (generic != generics.end() && !owners.contains({ref->file, ref->declaration.index})) return genericCall(file, id, call, expected, *ref, *fn, *fn->comptimeParameters, generic->second, mode);
                    if (auto it = owners.find({ref->file, ref->declaration.index}); it != owners.end() && (fn->comptimeParameters || typeParameters.contains(it->second))) {
                        const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax);
                        if (!path) return deferred;
                        if (entry->name && !memberVisible(index.members.at(it->second), *entry->name, entry->range))
                            return fail(entry->range, "type.private-field", "This member is private here.");
                        return genericMemberCall(file, id, call, expected, *ref, *fn, it->second, typeArgument(file, path->base), mode);
                    }
                    if (!fn->comptimeParameters && typeArguments(file, calleeID))
                        return fail(ast(file).exprs[calleeID.index].source, "type.argument-count", "This function has no compile-time parameters.");
                    function = fn;
                }
            }
            const auto& syntax = ast(file).exprs[calleeID.index].syntax;
            const auto* path = std::get_if<PathExpr>(&syntax);
            const auto callee = path && path->segment.operation && path->segment.operation->spelling ?
                qualifiedOperator(file, calleeID, *path, call.arguments) :
                expression(file, call.callee, fixedType(deferred), false, ExpressionUse::Callee);
            if (path && path->segment.name && !identity(entry) && record(file, calleeID).target && !record(file, calleeID).trait) {
                const auto ref = *record(file, calleeID).target;
                const auto* fn = std::get_if<FunctionDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                if (fn && fn->comptimeParameters) {
                    const auto owner = pathOwner(file, calleeID, *path);
                    if (const auto site = result.table[owner].declaration)
                        return genericMemberCall(file, id, call, expected, ref, *fn, *site, owner, mode);
                }
            }
            if (callee == deferred) {
                const auto& selected = record(file, calleeID);
                const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[calleeID.index].syntax);
                if (selected.traitOwner && selected.trait && selected.target) {
                    const auto ref = *selected.target;
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
                    auto pattern = parameterPattern({ref.file, ref.declaration.index}, *fn.comptimeParameters);
                    if (!pattern) return deferred;
                    pattern->signature = traitSignature(ref, *selected.traitOwner, *selected.trait, pattern->parameters);
                    return genericCall(file, id, call, expected, ref, fn, *fn.comptimeParameters, *pattern, mode, {}, deferred, selected.receiver);
                }
                if (member && selected.target && !selected.receiver.empty()) {
                    const auto ref = *selected.target;
                    const auto& fn = std::get<FunctionDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                    if (fn.comptimeParameters) {
                        auto owner = record(file, member->operand).type;
                        if (member->dereference) owner = result.table.valueType(result.table[owner].parts.front());
                        if (const auto site = result.table[owner].declaration)
                            return genericMemberCall(file, id, call, expected, ref, fn, *site, owner, mode, selected.receiver);
                    }
                }
            }
            if (callee == deferred && function && function->comptimeParameters) {
                // Record places even when the pack's parameter types are still unknown.
                for (const auto& arg : call.arguments.items) if (arg.value) {
                    const auto& syntax = ast(file).exprs[arg.value->index].syntax;
                    if (
                        std::holds_alternative<CallExpr>(syntax)
                        || std::holds_alternative<MemberExpr>(syntax)
                        || std::holds_alternative<IndexExpr>(syntax)
                        || std::holds_alternative<NameExpr>(syntax)
                    ) expression(file, *arg.value);
                }
                const auto returns = type(identity(entry)->file, function->result);
                if (result.table[returns].name == "void") return returns;
            }
            if (callee == deferred || callee == error) {
                for (const auto& arg : call.arguments.items)
                    if (arg.value && std::holds_alternative<CallExpr>(ast(file).exprs[arg.value->index].syntax)) expression(file, *arg.value);
                return callee;
            }
            const auto& shape = result.table[callee];
            if (shape.form == TypeForm::Iterator) {
                if (!call.arguments.items.empty()) return fail(call.arguments.at.source, "type.argument-count", "An iterator is resumed without arguments.");
                return result.table[shape.parts.back()].name == "^" ? shape.parts.front() : deferred;
            }
            if (shape.name == "^") return callee;
            if (shape.form != TypeForm::Function && shape.form != TypeForm::Closure)
                return fail(ast(file).exprs[call.callee.index].source, "type.not-callable", "A value of type " + result.table.spelling(callee) + " cannot be called.");
            std::vector<std::size_t> slots;
            auto& checked = record(file, id);
            if (path || std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<MemberExpr>(syntax)) {
                const auto& selected = record(file, calleeID);
                if (selected.traitDeclaration) function = std::get_if<FunctionDecl>(&syntaxOf(*selected.traitDeclaration));
                else if (selected.target) function = std::get_if<FunctionDecl>(&syntaxOf(*selected.target));
                if (function || (path && path->segment.operation) || !selected.receiver.empty()) {
                    checked.target = selected.target;
                    checked.instance = selected.instance;
                    checked.receiver = selected.receiver;
                    checked.builtin = selected.builtin;
                    checked.dispatchSlot = selected.dispatchSlot;
                    checked.traitReceiver = selected.traitReceiver;
                    if (checked.target && index.cImports.external(*checked.target) && index.cImports.external(*checked.target)->function)
                        return cCall(file, call, *checked.target, shape);
                }
            }
            const bool bound = function && !checked.receiver.empty();
            if (function && !bound && !function->parameters.items.empty() && function->parameters.items.front().receiver) {
                const auto& self = function->parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            if (!distribute(call.arguments, function ? &function->parameters : nullptr, shape.parts.size() - 1, slots, bound)) return error;
            checked.argumentSlots = slots;
            const auto signature = current ? expressionPattern(file, calleeID) : callee;
            const auto& patterns = result.table[signature].parts;
            const bool knownSignature = result.table[signature].form == shape.form && patterns.size() == shape.parts.size();
            if (signature != callee) local.expressionPatterns[{file, id.index}] = knownSignature ? patterns.front() : inferred;
            bool argumentsOK = true;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                if (const auto value = call.arguments.items[i].value) {
                    const auto slot = slots[i] + 1;
                    const auto pattern = knownSignature ? patterns[slot] : inferred;
                    if (expression(file, *value, {shape.parts[slot], pattern}, true, parameterUse(function, slots[i], shape)) == error) argumentsOK = false;
                }
            }
            return argumentsOK ? shape.parts.front() : error;
        }

        inline Expected destructuredField(Expected owner, const NameIndex::TypeMembers& members, const SpelledName& field) {
            const auto found = members.names.find(field.symbol);
            if (found == members.names.end() && !members.completeBody) return fixedType(deferred);
            const auto spelling = std::string(interner.text(field.symbol));
            if (found == members.names.end() || found->second.kind != "field")
                return fixedType(fail(field.at.source, "type.destructuring-field", "The source type has no field named '" + spelling + "'."));
            if (!memberVisible(members, field.symbol, field.at.source))
                return fixedType(fail(field.at.source, "type.private-field", "Field '" + spelling + "' is private here."));
            return memberTypes(owner, declarationType(std::get<DeclarationRef>(*found->second.identity)));
        }

        inline void destructuring(FileID file, const DestructuringStmt& stmt) {
            const auto source = expression(file, stmt.initializer);
            if (source == deferred || source == error) return;
            const Expected owner{source, expressionPattern(file, stmt.initializer)};
            const auto& shape = result.table[source];
            const auto* members = membersOf(source);
            const auto at = ast(file).exprs[stmt.initializer.index].source;
            if (members && (!members->completeBody || !concreteType(source))) return;
            if ((!members || members->enumeration) && !(stmt.positional && shape.form == TypeForm::Array)) {
                fail(at, "type.destructuring-source", stmt.positional ? "Positional destructuring needs a positional type or a fixed array." : "Named destructuring requires a compound value.");
                return;
            }
            if (stmt.positional) {
                if (members)
                    for (const auto ref : members->fields) {
                        const auto& field = fieldBinding(ref);
                        if (field.name && !memberVisible(*members, field.name->symbol, at)) {
                            fail(at, "type.private-field", "All fields must be visible for positional destructuring.");
                            return;
                        }
                    }
                const auto length = members ? members->fields.size() : shape.length.value_or(0);
                if (stmt.bindings.size() != length) {
                    fail(at, "type.destructuring-count", "The number of bindings must equal the number of elements.");
                    return;
                }
            }
            for (std::size_t i = 0; i < stmt.bindings.size(); ++i) {
                const auto [name, field] = stmt.names(stmt.bindings[i]);
                if (!name) continue;
                auto element = fixedType(deferred);
                if (!members) element = {shape.parts.front(), elementPattern(owner.pattern)};
                else if (stmt.positional) element = memberTypes(owner, declarationType(members->fields[i]));
                else if (field) element = destructuredField(owner, *members, *field);
                bind(*name, bindingType(element, stmt.mutableBindings));
            }
        }

        inline std::optional<ControlTarget> checkExit(FileID file, SourceRange at, const std::optional<SpelledName>& label, std::optional<ExprID> value, bool continuing) {
            for (std::size_t n = controls.size(); n > 0; --n) {
                const auto frame = controls[n - 1];
                if (label) {
                    if (!frame.label || frame.label->symbol != label->symbol) continue;
                }
                else if (value && frame.kind == ControlKind::PayloadlessHandler) {
                    fail(at, "type.unwrap-block-value", "The success variant has no payload, so this block handler cannot supply a value.");
                    return {};
                }
                else if (frame.kind != (value ? ControlKind::Value : ControlKind::Loop)) continue;
                if ((value && frame.kind != ControlKind::Value) || (continuing && frame.kind != ControlKind::Loop) || (!value && frame.kind == ControlKind::Value)) {
                    fail(at, "type.break-target", "This exit cannot supply the value required by its target.");
                    return {};
                }
                if (value) {
                    const auto actual = expression(file, *value, frame.expected.type == inferred ? fixedType(deferred) : frame.expected);
                    controls[n - 1].value = frame.value == deferred ? actual : commonResult(at, frame.value, actual, frame.expected.type);
                    controls[n - 1].values.push_back(*value);
                }
                if (!continuing && reachable) controls[n - 1].exits = true;
                return frame.target;
            }
            if (!label) fail(at, "type.break-target", "There is no enclosing target for this exit.");
            return {};
        }

        inline Expected successType(SourceRange at, Expected input, std::vector<DeclarationRef>& failures) {
            const auto source = input.type;
            if (source == deferred || source == error) return input;
            if (result.table[source].form == TypeForm::Nullable) return {result.table[source].parts.front(), elementPattern(input.pattern)};
            if (const auto* members = membersOf(source); members && members->enumeration) {
                if (!members->complete && result.table[source].parts.empty()) return fixedType(deferred);
                std::optional<Expected> success;
                for (auto ref : members->blocks) {
                    const auto& decl = std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                    bool failing = false;
                    for (std::size_t i = 0; i < decl.body.variants.size(); ++i) {
                        const auto* variant = std::get_if<Variant>(&decl.body.variants[i]);
                        if (!variant) { failing = true; continue; }
                        if (failing) failures.push_back({ref.file, ref.declaration, i});
                        else success = variant->payload ? memberTypes(input, type(ref.file, *variant->payload)) : fixedType(result.table.primitive("void"));
                    }
                }
                if (!failures.empty() && success) return *success;
            }
            return fixedType(fail(at, "type.unwrap", "Unwrapping requires a nullable value or an enum with failure variants."));
        }

        std::optional<Site> runtimeElseIf;

        inline SourceRange bodyRange(FileID file, BodySyntax body) const {
            if (auto expr = std::get_if<ExprID>(&body)) return ast(file).exprs[expr->index].source;
            return ast(file).stmts[std::get<StmtID>(body).index].source;
        }

        inline void markBranch(SourceRange at, bool checked) {
            result.checkedBranches[at.file].mark(at, checked);
            if (current && current->contains(at)) current->checkedBranches[{at.begin, at.end}] = checked;
        }

        inline std::optional<bool> knownCondition(FileID file, ExprID id) {
            const auto& value = record(file, id);
            const auto& type = result.table[value.type];
            if (value.condition) return {};
            if ((type.name == "bool" || type.form == TypeForm::TraitImplementation || type.form == TypeForm::Nullable) && value.constantBits)
                return *value.constantBits != 0;
            if (type.form == TypeForm::Nullable && value.constantValue && result.table[*value.constantValue].function) return true;
            return {};
        }

        struct BranchChoice {
            std::optional<bool> known;
            bool pending = false;
        };

        inline BranchChoice chooseBranch(FileID file, SourceRange at, const ConditionHead& head, BodySyntax yes, std::optional<BodySyntax> no) {
            conditionHead(file, head);
            const auto known = head.type || runtimeElseIf == Site{file, at.begin} ? std::nullopt : knownCondition(file, head.condition);
            // A default body can depend on the implementation even without
            // generic parameters. Neither arm has been selected at this point.
            if (!known && validatingDefault() && pendingConstant(file, head.condition)) return {{}, true};
            record(file, head.condition).compileTimeBranch = known;
            markBranch(bodyRange(file, yes), !known || *known);
            if (no) markBranch(bodyRange(file, *no), !known || !*known);
            return {known};
        }

        inline void conditionHead(FileID file, const ConditionHead& head) {
            const auto source = constantExpression(file, head.condition, fixedType(deferred));
            if (!head.type) { condition(file, head.condition, source); return; }
            std::vector<DeclarationRef> failures;
            const auto success = successType(head.at.source, {source, expressionPattern(file, head.condition)}, failures);
            const auto declared = type(file, *head.type);
            const auto want = result.table.valueType(declared);
            if (result.table[success.type].name == "void" && want == inferred) {
                fail(head.at.source, "type.unwrap-binding", "This success variant has no payload to bind.");
            }
            else if (!result.table.accepts(want, success.type, false)) fail(head.at.source, "type.unwrap-binding", "The success value does not match the declared binding type.");
            const auto binding = want == inferred ? success : Expected{declared, writtenPattern(file, *head.type, declared)};
            bind(head.name, bindingType(binding, result.table[declared].form == TypeForm::Mutable));
        }

        inline TypedStatement& statementRecord(FileID file, StmtID id) {
            const auto at = ast(file).stmts[id.index].source;
            return current && current->contains(at) ? current->statements[id.index] : result.files.at(file).statements[id.index];
        }

        inline bool statement(FileID file, StmtID id, ID returns) {
            const bool normal = checkStatement(file, id, returns);
            statementRecord(file, id).type = result.table.primitive(normal ? "void" : "^");
            return normal;
        }

        inline bool checkStatement(FileID file, StmtID id, ID returns) {
            const auto& node = ast(file).stmts[id.index];
            const auto& syntax = node.syntax;
            if (const auto* block = std::get_if<BlockStmt>(&syntax)) {
                const bool entry = reachable;
                bool normal = !block->hole;
                for (auto item : block->statements) {
                    reachable = entry && normal;
                    if (!statement(file, item, returns)) normal = false;
                }
                reachable = entry;
                return normal;
            }
            else if (const auto* decl = std::get_if<DeclarationStmt>(&syntax)) {
                declaration(file, decl->declaration, true);
                if (const auto* vars = std::get_if<VariableDecl>(&ast(file).decls[decl->declaration.index].syntax))
                    for (const auto& item : vars->declarators)
                        if (result.table[record(file, item.initializer).type].name == "^") return false;
            }
            else if (const auto* unpack = std::get_if<DestructuringStmt>(&syntax)) {
                destructuring(file, *unpack);
            }
            else if (const auto* jump = std::get_if<BreakStmt>(&syntax)) {
                statementRecord(file, id).target = checkExit(file, node.source, jump->label, jump->value, false);
                return false;
            }
            else if (const auto* next = std::get_if<ContinueStmt>(&syntax)) {
                statementRecord(file, id).target = checkExit(file, node.source, next->label, {}, true);
                return false;
            }
            else if (const auto* ret = std::get_if<ReturnStmt>(&syntax)) {
                if (result.table[returns].name == "^") {
                    if (!ret->value || result.table[expression(file, *ret->value)].name != "^")
                        fail(node.source, "type.noreturn", "A function returning ^ cannot return.");
                }
                else if (ret->value) expression(file, *ret->value, {returns, returnPattern});
                else if (returns != deferred && returns != error && result.table[returns].name != "void")
                    fail(node.source, "type.return-value", "A return value of type " + result.table.spelling(returns) + " is required.");
                return false;
            }
            else if (const auto* body = std::get_if<ExpressionBodyStmt>(&syntax)) {
                expression(file, body->expression, {returns, returnPattern});
                return false;
            }
            else if (const auto* stmt = std::get_if<ExpressionStmt>(&syntax))
                return result.table[expression(file, stmt->expression, fixedType(deferred), false, ExpressionUse::Discarded)].name != "^";
            else if (const auto* branch = std::get_if<IfStmt>(&syntax)) {
                const auto [known, pending] = chooseBranch(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                if (pending) return false;
                controls.push_back({ControlKind::Statement, branch->label, {id}});
                const bool yes = (!known || *known) && statement(file, branch->thenBranch, returns);
                const auto saved = runtimeElseIf;
                if (!known && branch->otherwise) runtimeElseIf = Site{file, bodyRange(file, *branch->otherwise).begin};
                const bool no = (!known || !*known) && (!branch->otherwise || statement(file, *branch->otherwise, returns));
                runtimeElseIf = saved;
                const bool exits = controls.back().exits;
                controls.pop_back();
                return result.table[record(file, branch->head.condition).type].name != "^" && (yes || no || exits);
            }
            else if (const auto* loop = std::get_if<ForStmt>(&syntax)) {
                controls.push_back({ControlKind::Loop, loop->label, {id}});
                const bool entry = reachable;
                bool canFinish = loop->head.has_value();
                bool enters = true;
                if (loop->head) {
                    if (const auto* c = std::get_if<CStyleFor>(&*loop->head)) {
                        if (c->initializer) std::visit(
                            [&](auto init) {
                                if constexpr (std::is_same_v<decltype(init), DeclID>) {
                                    declaration(file, init, true);
                                    if (const auto* vars = std::get_if<VariableDecl>(&ast(file).decls[init.index].syntax))
                                        for (const auto& item : vars->declarators)
                                            if (result.table[record(file, item.initializer).type].name == "^") enters = false;
                                }
                                else enters = result.table[expression(file, init)].name != "^";
                            },
                            *c->initializer
                        );
                        const auto value = expression(file, c->condition);
                        condition(file, c->condition, value);
                        enters &= result.table[value].name != "^";
                        const auto bits = result.table[value].name == "bool" ? record(file, c->condition).constantBits : std::nullopt;
                        canFinish = enters && (!bits || !*bits);
                        enters &= !bits || *bits;
                        reachable = entry && enters;
                        if (c->step) expression(file, *c->step);
                    }
                    else if (const auto* iterator = std::get_if<IteratorFor>(&*loop->head)) {
                        if (const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[iterator->iterable.index].syntax)) {
                            const auto binding = iterator->type ? type(file, *iterator->type) : deferred;
                            const auto item = result.table.valueType(binding);
                            if (item == inferred && range->first && range->last && literals(file).matches(*range->first) && literals(file).matches(*range->last))
                                fail(node.source, "type.iteration-type", "Give the loop variable a type to determine the range bounds.");
                            const auto value = rangeType(file, *range, item == inferred ? deferred : item);
                            finish(file, iterator->iterable, value, deferred, false);
                            if (value != error && value != deferred) {
                                statementRecord(file, id).iterator = iteratorType(file, iterator->iterable, value, result.table[binding].form == TypeForm::Mutable);
                                const auto element = result.table[value].parts.front();
                                const auto pattern = iterator->type && item != inferred ? writtenPattern(file, *iterator->type, binding) : element;
                                bind(iterator->name, bindingType({element, pattern}, result.table[binding].form == TypeForm::Mutable));
                            }
                        }
                        else {
                            const auto source = expression(file, iterator->iterable);
                            const auto binding = iterator->type ? type(file, *iterator->type) : inferred;
                            const auto iter = iteratorType(file, iterator->iterable, source, result.table[binding].form == TypeForm::Mutable);
                            const auto& shape = result.table[iter];
                            if (shape.form == TypeForm::Iterator) {
                                statementRecord(file, id).iterator = iter;
                                const auto& pointer = result.table[shape.parts.front()];
                                if (pointer.form == TypeForm::Pointer) {
                                    const auto item = result.table.valueType(pointer.parts.front());
                                    const auto declared = result.table.valueType(binding);
                                    if (declared != inferred && declared != item) fail(node.source, "type.iteration-type", "The loop binding must match the element type.");
                                    const bool mutableBinding = result.table[binding].form == TypeForm::Mutable;
                                    if (mutableBinding && result.table[pointer.parts.front()].form != TypeForm::Mutable)
                                        fail(iterator->at.source, "own.loop-grant", "The iterable must grant access to mutable elements.");
                                    auto pattern = expressionPattern(file, iterator->iterable);
                                    if (const auto op = record(file, iterator->iterable).iterationOperator) {
                                        const auto& returns = operatorDecl(*op).result;
                                        if (returns) pattern = specializeType(pattern, type(op->file, *returns));
                                    }
                                    if (result.table[pattern].form == TypeForm::Iterator) pattern = elementPattern(pattern);
                                    const auto element = declared == inferred ? elementPattern(pattern) : writtenPattern(file, *iterator->type, binding);
                                    bind(iterator->name, bindingType({item, element}, mutableBinding));
                                }
                                canFinish = result.table[shape.parts.back()].name != "^";
                            }
                            else if (shape.name == "^") enters = canFinish = false;
                        }
                    }
                    else if (const auto* range = std::get_if<RangeFor>(&*loop->head)) {
                        const auto source = expression(file, range->range);
                        statementRecord(file, id).iterator = iteratorType(file, range->range, source, false);
                    }
                }
                reachable = entry && enters;
                statement(file, loop->body, returns);
                reachable = entry;
                const bool exits = controls.back().exits;
                controls.pop_back();
                return canFinish || exits;
            }
            return true;
        }

        inline void checkLayout(ID value, std::set<ID>& inspected, std::set<ID>& visiting) {
            const auto* members = membersOf(value);
            if (!members || !members->complete || inspected.contains(value)) return;
            visiting.insert(value);
            const auto inspect = [&](ID child, SourceRange at) {
                while (result.table[child].form == TypeForm::Array) {
                    if (result.table[child].length == 0) return;
                    child = result.table[child].parts.front();
                }
                child = result.table.valueType(child);
                if (visiting.contains(child)) fail(at, "type.recursive-layout", "This field or payload would make the value contain itself.");
                else checkLayout(child, inspected, visiting);
            };
            std::set<std::size_t> fieldNames;
            for (auto field : members->fields) {
                const auto& item = fieldBinding(field);
                if (item.name && !fieldNames.insert(item.name->symbol.index).second)
                    fail(item.name->at.source, "type.duplicate-field", "This field name is already declared.");
                inspect(declarationType(field), item.at.source);
            }
            if (members->enumeration) for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                const auto ref = *identityOf(target);
                const auto& variant = variantItem(ref);
                if (variant.payload) inspect(type(ref.file, *variant.payload), variant.at.source);
            }
            visiting.erase(value);
            inspected.insert(value);
        }

        inline void checkEnum(DeclarationRef declaration, const EnumDecl& decl, ID enumType) {
            const auto file = declaration.file;
            const auto* members = membersOf(enumType);
            if (!members || !members->completeBody || decl.body.variants.empty() || result.enums.contains(enumType)) return;
            const auto tag = enumTag(*members);
            auto& layout = result.enums[enumType];
            layout.tag = tag;
            const bool untagged = result.table[tag].name == "void";
            if (!untagged && tag != inferred && !result.table[tag].name.starts_with('u')) {
                if (decl.tagType) fail(ast(file).types[decl.tagType->index].source, "type.enum-tag", "An enum tag must be unsigned or void.");
                return;
            }
            const unsigned width = tag == inferred || untagged ? 64 : TypeTable::width(result.table[tag].name);
            if (!width) return;
            const auto max = IntegerValue{width, false}.mask();
            std::set<std::uint64_t> used;
            std::optional<std::uint64_t> next{0};
            bool overflow = false;
            std::optional<SourceRange> second;
            std::size_t successes = 0;
            bool failing = false;
            for (std::size_t i = 0; i < decl.body.variants.size(); ++i) {
                const auto& entry = decl.body.variants[i];
                const auto* item = std::get_if<Variant>(&entry);
                if (!item) {
                    failing = true;
                    if (successes != 1) fail(second.value_or(std::get<FailureSection>(entry).at.source), "type.enum-success", "A failure section requires exactly one success variant.");
                    continue;
                }
                if (!failing && ++successes == 2) second = item->at.source;
                if (item->payload) layout.payloadTypes[{file, item->payload->index}] = specializeType(enumType, type(file, *item->payload));
                if (untagged) {
                    if (!item->payload || item->tag || failing) fail(item->at.source, "type.untagged-variant", "An untagged variant requires a payload and cannot have a discriminant or be a failure.");
                    continue;
                }
                if (item->tag) {
                    overflow = false;
                    next.reset();
                    const auto t = expression(file, *item->tag, fixedType(tag == inferred ? deferred : tag));
                    if (t == error || t == deferred) { next.reset(); continue; }
                    if (!result.table[t].name.starts_with('u')) { fail(item->at.source, "type.enum-tag", "A discriminant must be unsigned."); continue; }
                    next = record(file, *item->tag).constantBits;
                    if (!next) { fail(item->at.source, "type.enum-constant", "A discriminant must be compile-time known."); continue; }
                }
                if (!next) {
                    if (overflow) fail(item->at.source, "type.enum-overflow", "The discriminant exceeds the tag range.");
                    continue;
                }
                if (!used.insert(*next).second) fail(item->at.source, "type.enum-discriminant", "Another variant has the same discriminant.");
                layout.discriminants.emplace_back(DeclarationRef{file, declaration.declaration, i}, *next);
                overflow = *next == max;
                if (overflow) next.reset();
                else ++*next;
            }
            if (tag == inferred && !used.empty()) {
                const auto largest = *used.rbegin();
                for (const auto bits : {8u, 16u, 32u, 64u}) {
                    if (largest > IntegerValue{bits, false}.mask()) continue;
                    layout.tag = result.table.primitive("u" + std::to_string(bits));
                    break;
                }
            }
        }

        inline bool containsYield(FileID file, SourceRange body) const {
            const auto inside = [](SourceRange outer, SourceRange inner) {
                return outer.begin <= inner.begin && inner.end <= outer.end;
            };
            const auto& tree = ast(file);
            return std::ranges::any_of(
                tree.stmts,
                [&](const auto& stmt) {
                    return std::holds_alternative<YieldStmt>(stmt.syntax)
                        && inside(body, stmt.source)
                        && !std::ranges::any_of(
                            tree.exprs,
                            [&](const auto& expr) {
                                return std::holds_alternative<LambdaExpr>(expr.syntax) && inside(body, expr.source) && inside(expr.source, stmt.source);
                            }
                        );
                }
            );
        }

        inline void functionBody(FileID file, const FunctionDecl& fn, ID callable) {
            auto parts = result.table[callable].parts;
            if (parts.empty()) {
                parts.push_back(type(file, fn.result));
                for (const auto& p : fn.parameters.items) parts.push_back(p.type ? type(file, *p.type) : deferred);
            }
            callableBody(file, fn, parts);
        }

        template<typename Callable>
        inline void callableBody(FileID file, const Callable& fn, const std::vector<ID>& parts) {
            for (std::size_t i = 0; i < fn.parameters.items.size(); ++i) {
                const auto& param = fn.parameters.items[i];
                auto bindingType = parts[i + 1];
                if (param.transfer && (param.mutableReceiver || (param.type && result.table[type(file, *param.type)].form == TypeForm::Mutable)))
                    bindingType = result.table.wrap(TypeForm::Mutable, bindingType);
                const auto pattern = param.type ? writtenPattern(file, *param.type, bindingType) : ownerPattern(bindingType);
                bind(param.name, {bindingType, pattern});
                for (auto value : param.defaults) checkDefault(file, value, {parts[i + 1], pattern});
            }
            if (fn.body) {
                if (result.table[parts.front()].form == TypeForm::Iterator && containsYield(file, ast(file).stmts[fn.body->index].source)) return;
                const auto savedReturn = std::exchange(returnType, parts.front());
                const std::optional<TypeID> output = fn.result;
                const auto savedPattern = std::exchange(returnPattern, output ? writtenPattern(file, *output, returnType) : returnType);
                auto savedControls = std::exchange(controls, {});
                const auto entry = std::exchange(reachable, true);
                const auto at = ast(file).stmts[fn.body->index].source;
                if (statement(file, *fn.body, parts.front()) && result.table[parts.front()].name != "void" && !index.files.at(file)->hasError(at))
                    fail(closing(at), "type.return-path", "The end of this function is reachable without a return value.");
                reachable = entry;
                controls = std::move(savedControls);
                returnType = savedReturn;
                returnPattern = savedPattern;
            }
        }

        inline void declaration(FileID file, DeclID id, bool body) {
            const auto& syntax = ast(file).decls[id.index].syntax;
            const DeclarationRef ref{file, id};
            if (const auto* exported = std::get_if<ExportDecl>(&syntax)) {
                const DeclarationRef target{file, exported->declaration};
                const auto* fn = std::get_if<FunctionDecl>(&ast(file).decls[target.declaration.index].syntax);
                if (body && exported->cLinkage && fn && fn->name) {
                    const auto sig = declarationType(target);
                    if (fn->comptimeParameters || !cCompatible(sig))
                        fail(fn->name->at.source, "type.c-export-signature", "A C export requires a non-generic C-compatible closure signature.");
                    else if (!result.cExports.emplace(fn->name->symbol, target).second)
                        fail(fn->name->at.source, "type.c-export-duplicate", "Another function exports this C symbol.");
                }
                declaration(file, exported->declaration, body);
            }
            else if (const auto* member = std::get_if<MemberDecl>(&syntax)) declaration(file, member->declaration, body);
            else if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                const auto actual = declarationType(ref);
                bind(alias->name, {actual, writtenPattern(file, alias->target, actual)});
            }
            else if (const auto* record = std::get_if<TypeDecl>(&syntax)) {
                bind(record->name, fixedType(declarationType(ref)));
                if (!record->parameters && (!body || permittedType(declarationType(ref), record->condition ? record->condition->at.source : ast(file).decls[id.index].source)))
                    for (auto child : record->body.members) declaration(file, child, body);
                if (body && record->parameters && record->name) {
                    const auto* members = membersOf(nominal(ref, *record->name));
                    if (members && members->blocks.front() == ref) for (auto field : members->fields) {
                        const auto init = fieldBinding(field).initializer;
                        if (!init) continue;
                        const auto element = declarationType(field);
                        if (!concreteType(element) || dependsOnParameter(ast(field.file).exprs[init->index].source))
                            checkGenericDefault(field.file, *init, element);
                        else fieldDefault(field, deferred, element);
                    }
                }
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                bind(enumeration->name, fixedType(declarationType(ref)));
                if (!enumeration->parameters && (!body || permittedType(declarationType(ref), enumeration->condition ? enumeration->condition->at.source : ast(file).decls[id.index].source))) {
                    if (body) checkEnum(ref, *enumeration, declarationType(ref));
                    for (auto child : enumeration->body.members) declaration(file, child, body);
                }
            }
            else if (const auto* d = std::get_if<DestructorDecl>(&syntax); d && body) {
                auto owner = ownerType(file, id);
                bind(d->receiver, bindingType({owner, ownerPattern(owner)}, d->mutableReceiver));
                const auto saved = std::exchange(returnType, result.table.primitive("void"));
                statement(file, d->body, returnType);
                returnType = saved;
            }
            else if (const auto* d = std::get_if<DupDecl>(&syntax); d && body && d->condition)
                expression(file, d->condition->expression, fixedType(result.table.primitive("bool")));
            else if (const auto* impl = std::get_if<TraitImplementationDecl>(&syntax)) {
                const auto it = implementationOwners.find({file, id.index});
                if (!impl->condition || (it != implementationOwners.end() && implementationEnabled(ref, it->second)))
                    for (auto child : impl->body.members)
                        if (std::holds_alternative<OperatorDecl>(ast(file).decls[child.index].syntax)) declaration(file, child, body);
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&syntax); op && body) {
                const auto owner = ownerType(file, id);
                if (owner == deferred || index.files.at(file)->hasError(op->parameters.at.source)) return;
                const auto name = op->operation.spelling ? interner.text(*op->operation.spelling) : std::string_view{};
                const auto at = op->operation.at.source;
                if (std::ranges::none_of(op->parameters.items, [](const Parameter& p) { return p.receiver; }))
                    fail(at, "type.operator-receiver", "An operator function needs a self receiver.");
                const auto sig = declarationType(ref);
                const auto returns = op->result ? type(file, *op->result) : deferred;
                if ((name == "++" || name == "--") && returns != result.table.primitive("void"))
                    fail(at, "type.operator-result", "Increment and decrement must return void.");
                if ((name == "==" || name == "<" || name == ">") && returns != result.table.primitive("bool"))
                    fail(at, "type.operator-result", "A comparison operator must return bool.");
                if (
                    name == "if"
                    && op->result
                    && !std::holds_alternative<BuiltinType>(ast(file).types[op->result->index].syntax)
                    && returns != deferred
                    && returns != error
                    && returns != result.table.primitive("bool")
                )
                    fail(at, "type.condition-result", "op if must return bool.");
                if (sig == deferred || sig == error) return;
                const auto& parts = result.table[sig].parts;
                result.operatorSignatures[{file, id.index}] = sig;
                validateIndex(ref, owner, sig);
                if (
                    op->parameters.items.size() == 2
                    && op->parameters.items.back().receiver
                    && parts[1] == owner
                    && !implementationOwners.contains({file, id.index})
                ) {
                    if (const auto left = ownOperator(owner, name, 2, 0)) {
                        const auto& other = result.table[declarationType(*left)].parts;
                        if (other.size() == 3 && result.table.accepts(other[2], owner, false))
                            result.diagnostics.push_back({"type.unused-right-operator", "The left form is always chosen for these operand types.", at, {}, DiagnosticSeverity::Warning});
                    }
                }
                if (op->body) callableBody(file, *op, parts);
            }
            else if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                const auto callable = declarationType(ref);
                bind(fn->name, fixedType(callable));
                if (body && fn->name && interner.text(fn->name->symbol) == "main" && !ast(file).module && !owners.contains({file, id.index})) {
                    if (fn->comptimeParameters) fail(fn->comptimeParameters->at.source, "type.entry-parameters", "The entry point cannot have compile-time parameters.");
                    const auto returns = type(file, fn->result);
                    const auto at = ast(file).types[fn->result.index].source;
                    if (
                        returns != error
                        && returns != deferred
                        && returns != inferred
                        && result.table[returns].name != "i32"
                        && !std::ranges::any_of(names.at(file).diagnostics, [&](const Diagnostic& d) { return d.code == "resolve.entry-result" && d.range.begin == at.begin; })
                    )
                        fail(at, "type.entry-result", "The entry point must return i32.");
                }
                if (body && type(file, fn->result) == inferred) fail(ast(file).types[fn->result.index].source, "type.return-type", "Write the return type of a named function.");
                if (index.cImports.external(ref) || !body || fn->comptimeParameters || (callable == deferred && type(file, fn->result) == deferred)) return;
                if (!permits(ref, fn->condition, fn->name, {}, {}, {}, fn->condition ? fn->condition->at.source : ast(file).decls[id.index].source)) {
                    if (fn->body) markBranch(ast(file).stmts[fn->body->index].source, false);
                    return;
                }
                functionBody(file, *fn, callable);
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                    const auto& item = vars->declarators[i];
                    if (item.comptimeParameters) {
                        if (body) {
                            const auto* qual = std::get_if<QualifierType>(&ast(file).types[vars->type.index].syntax);
                            if (qual && interner.text(qual->qualifier) == "!")
                                fail(item.at.source, "type.constant-mutable", "A parametric constant must be immutable.");
                            const auto& expr = ast(file).exprs[item.initializer.index];
                            if (
                                const auto* binary = std::get_if<BinaryExpr>(&expr.syntax);
                                binary
                                && (interner.text(binary->operation) == "|" || interner.text(binary->operation) == "&")
                                && (namesType(file, binary->left) || namesType(file, binary->right))
                            )
                                fail(expr.source, "type.trait-operand", "Group the trait expression before querying it with 'in'.");
                            if (runtimeInput(file, item.initializer))
                                invalidConstantInitializer(ast(file).exprs[item.initializer.index].source);
                        }
                        continue;
                    }
                    auto declaredType = declarationType({file, id, i});
                    // declarationType already checked the initializer of an inferred binding.
                    const bool deduced = current && body && result.table.valueType(type(file, vars->type)) == inferred;
                    const auto pattern = deduced ? expressionPattern(file, item.initializer) : writtenPattern(file, vars->type, declaredType);
                    bind(item.name, {declaredType, pattern});
                    if (index.cImports.external(ref)) continue;
                    if (body && scope(ast(file).decls[id.index].source).initialized.insert({file, id.index, i}).second && declaredType != deferred)
                        constantExpression(file, item.initializer, {declaredType, pattern});
                    if (body && item.name && result.table[declaredType].form != TypeForm::Mutable) {
                        const Site site{file, item.name->at.source.begin};
                        const auto value = knownValue(file, item.initializer, declaredType);
                        if (value != deferred && !needsRelocation(value)) constantsByBinding[{current, site}] = value;
                    }
                }
            }
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) {
                for (std::size_t i = 0; i < fields->fields.size(); ++i) {
                    const auto& field = fields->fields[i];
                    auto fieldType = declarationType(ref);
                    bind(field.name, fixedType(fieldType));
                    if (body && result.table.inferredArray(fieldType)) fail(field.at.source, "type.array-length", "A field needs a fixed array length.");
                    if (body && result.table[fieldType].form == TypeForm::Mutable) fail(field.at.source, "type.field-mutability", "A field takes its mutability from its containing place.");
                    if (body && field.initializer) fieldDefault({file, id, i}, deferred, fieldType);
                }
            }
        }
    };
} // namespace AOO