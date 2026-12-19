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

#include "ArgumentDistribution.hpp"
#include "GenericBodyChecks.hpp"
#include "syntax/generators.hpp"
#include "GenericFunction.hpp"
#include "InstantiationLimits.hpp"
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
        const std::size_t maxInstantiationDepth;

        inline TypeChecker(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner, std::size_t depth) :
            index(index),
            names(names),
            interner(interner),
            maxInstantiationDepth(depth)
        {}

        inline ProgramTypes check(GenericDefinitions* definitions = nullptr) try {
            recordingAliasApplications = definitions != nullptr;
            auto displayNames = std::make_shared<ConstantDisplayNames>();
            for (const auto& [site, members] : index.members) {
                auto& compound = displayNames->compounds.emplace(site, ConstantDisplayNames::Compound{members.positional, {}}).first->second;
                for (auto field : members.fields) {
                    const auto* declaration = std::get_if<FieldDecl>(&syntaxOf(field));
                    const auto name = declaration ? declaration->fields[field.declarator].name : std::nullopt;
                    compound.fields.emplace_back(name ? interner.text(name->symbol) : std::string_view{});
                }
                if (members.enumeration) for (const auto& [symbol, target] : members.names) {
                    const auto* ref = identityOf(target);
                    if (ref && target.kind == "variant") displayNames->variants.emplace(Key{ref->file, ref->declaration.index, ref->declarator}, interner.text(symbol));
                }
            }
            result.table.constantNames = std::move(displayNames);
            for (const auto& [file, input] : index.files) {
                result.files[file].expressions.resize(input->ast.exprs.size());
                literalSubtrees[file].resize(input->ast.exprs.size());
                auto& uses = parameterUses[file];
                auto& aliases = aliasUses[file];
                for (const auto& name : names.at(file).uses) {
                    if ((name.target.kind == "comptime-parameter" || name.target.kind == "pack") && name.target.binding) uses.push_back(&name);
                    if (const auto* ref = identity(&name)) {
                        const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
                        if (alias && !alias->trait) aliases.push_back(name.range.begin);
                    }
                }
                std::ranges::sort(aliases);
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
                    if (ref != members.duplications.front()) fail(ast(ref.file).decls[ref.declaration.index].source, "own.duplicate-dup", "This type already declares a `dup` mode.");
                std::optional<DeclarationRef> condition;
                const auto complement = findOperator(members.operators, "!", 1, 0);
                for (auto ref : members.operators) {
                    owners.emplace(Site{ref.file, ref.declaration.index}, owner);
                    const auto& op = operatorDecl(ref);
                    if (!op.operation.spelling || interner.text(*op.operation.spelling) != "if") continue;
                    const auto at = op.operation.at.source;
                    if (condition) fail(at, "type.condition-duplicate", "The type already declares `op if`.");
                    else condition = ref;
                    if (complement) fail(at, "type.condition-operator", "A type cannot declare both `op if` and `op!`.");
                    if (op.parameters.items.size() != 1 || !op.parameters.items.front().receiver)
                        fail(at, "type.condition-receiver", "`op if` takes exactly one `self` receiver.");
                    if (
                        op.result
                        && std::holds_alternative<BuiltinType>(ast(ref.file).types[op.result->index].syntax)
                        && type(ref.file, *op.result) != result.table.primitive("bool")
                    )
                        fail(at, "type.condition-result", "`op if` must return `bool`.");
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
                    if (decl.target) indexOutOfLineImplementation(impl, *decl.target);
                }
            // The identities of all implementations must be visible before a use
            // in a trait argument, alias or target type can test a constraint.
            collectingImplementations = false;
            concreteTypes.clear();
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
                            fail(tree.exprs[i].source, "own.dup-cycle", "This condition depends on the `dup` mode it defines.");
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
            checkInterfaces();
            std::set<ID> inspected, visiting;
            for (const auto& [owner, members] : index.members) {
                const auto value = declarationType({owner.first, DeclID{owner.second}});
                if (value == deferred || value == error) continue;
                checkLayout(value, inspected, visiting);
            }
            std::size_t checkedInstances = 0;
            const auto checkPendingInstances = [&] {
                do {
                    while (checkedInstances < result.instances.size()) checkInstance(checkedInstances++);
                    completePackedDispatch();
                } while (checkedInstances < result.instances.size());
            };
            checkPendingInstances();
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                if (concreteType(id)) validateImplementations(id);
                duplication(id);
                checkPendingInstances();
                const auto* m = membersOf(id);
                if (!m || result.table[id].parts.empty() || !concreteType(id)) continue;
                for (auto field : m->fields) {
                    if (!fieldBinding(field).initializer) continue;
                    const auto element = result.fieldTypes.find({id, field.file, field.declaration.index, field.declarator});
                    if (element != result.fieldTypes.end()) fieldDefault(field, id, element->second);
                }
                if (!m->destructors.empty()) {
                    const auto ref = m->destructors.front();
                    countInstance(ast(ref.file).decls[ref.declaration.index].source);
                    result.destructorInstances[id] = result.instances.size();
                    FunctionInstance specialized{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, result.table[id].parts, {}, {}};
                    specialized.owner = id;
                    result.instances.push_back(std::move(specialized));
                }
                checkPendingInstances();
            }
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                const auto* m = membersOf(id);

                if (!m || result.table[id].parts.empty() || rejectedTypes.contains(id) || !concreteType(id)) continue;
                checkLayout(id, inspected, visiting);
                if (m->enumeration)
                    for (auto ref : m->blocks) checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
            }
            std::set<Key> checkedGlobals;
            for (const auto& [file, scope] : index.graph.files) for (const auto& [name, binding] : scope.names) {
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
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                if (result.table[id].form == TypeForm::Function) {
                    auto closure = result.table[id];
                    closure.form = TypeForm::Closure;
                    result.table.intern(std::move(closure));
                }
                else if (result.table[id].form == TypeForm::Closure && cCompatible(id)) result.cClosures.insert(id);
            }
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
                                && d.message == other.message
                                && d.context == other.context;
                        }
                    )
                ) result.diagnostics.push_back(d);
            }
            std::erase_if(result.diagnostics, [&](const Diagnostic& diagnostic) { return result.discarded(diagnostic.range); });
            // These diagnostics describe the discarded range itself.
            for (auto& warning : discardedWarnings) result.diagnostics.push_back(std::move(warning));
            for (auto& [site, diagnostic] : defaultDiagnostics)
                result.diagnostics.push_back(std::move(diagnostic));
            TypeChecker definitionEvaluation(index, names, interner, maxInstantiationDepth);
            std::optional<TypeChecker> definitionTypeEvaluation;
            GenericBodyChecks::check(index, names, interner, exposures,
                [&](FileID file, ExprID id) -> std::optional<bool> {
                    if (!definitionConditionInput(file, id, definitionEvaluation)) return {};
                    definitionEvaluation.prepareDefinitionEvaluation(file);
                    const auto actual = definitionEvaluation.constantExpression(file, id, fixedType(deferred));
                    const auto value = actual == error || !definitionEvaluation.result.diagnostics.empty()
                        ? std::nullopt : definitionEvaluation.knownCondition(file, id);
                    definitionEvaluation.result.diagnostics.clear();
                    return value;
                },
                [&](FileID file, ExprID callee, const Arguments& args) {
                    return definitionArgumentTypes(file, callee, args, definitionEvaluation);
                },
                [&](FileID file, TypeID left, TypeID right) {
                    if (!definitionTypeEvaluation) definitionTypeEvaluation.emplace(*this);
                    return definitionTypeEvaluation->equivalentDefinitionTypes(file, left, right);
                },
                [&](FileID file, TypeID written) -> std::optional<bool> {
                    if (!definitionTypeEvaluation) definitionTypeEvaluation.emplace(*this);
                    auto& checker = *definitionTypeEvaluation;
                    const auto before = checker.result.diagnostics.size();
                    std::optional<bool> implicit;
                    try {
                        const auto pack = std::exchange(checker.readingPackPattern, true);
                        const auto type = checker.type(file, written);
                        checker.readingPackPattern = pack;
                        if (checker.concreteType(type)) implicit = checker.duplication(type) == DupMode::Implicit;
                    } catch (const InstantiationLimit&) {
                        checker.readingPackPattern = false;
                    }
                    if (checker.result.diagnostics.size() != before) implicit.reset();
                    checker.result.diagnostics.resize(before);
                    return implicit;
                },
                [&](FileID file, ExprID id) {
                    if (!hasUnboundDefinitionOperands(file, id)) return std::vector<Diagnostic>{};
                    definitionEvaluation.prepareDefinitionEvaluation(file);
                    definitionEvaluation.expression(file, id);
                    auto issues = std::exchange(definitionEvaluation.result.diagnostics, {});
                    std::erase_if(issues, [](const Diagnostic& issue) {
                        return issue.code != "type.null-context" && issue.code != "type.initializer"
                            && issue.code != "type.binary-operator" && issue.code != "type.comparison";
                    });
                    return issues;
                }, result);
            if (definitions) {
                TypeChecker evaluation = *this;
                evaluation.checkDefinitions(*definitions);
            }
            return std::move(result);
        } catch (const InstantiationLimit& limit) {
            // Partially built instances cannot be lowered. Keep the source
            // index usable for navigation and the next editor snapshot.
            ProgramTypes stopped;
            stopped.stopped = true;
            stopped.diagnostics = std::move(result.diagnostics);
            stopped.diagnostics.push_back(limit.diagnostic);
            for (const auto& [file, input] : index.files)
                stopped.files[file].expressions.resize(input->ast.exprs.size());
            return stopped;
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
        struct AliasedImplementation {
            DeclarationRef implementation;
            GenericFunction pattern;
            const ComptimeParameterList* parameters;
        };
        std::map<Site, std::vector<AliasedImplementation>> aliasedImplementations;
        std::map<ID, std::map<ID, ID>> implementationArguments;
        std::map<Site, std::vector<SourceRange>> implementationBodies;
        std::set<ID> indexedSpecializations;
        std::map<FileID, std::vector<std::pair<SourceRange, DeclarationRef>>> localTraits;
        // Contextual typing uses the concrete type. Bare variants additionally
        // need the type as seen before specializing the enclosing declaration.
        struct Expected {
            ID type, pattern;
            bool operandProbe;
            bool allowUntyped;
            Expected(ID type, ID pattern, bool operandProbe = false, bool allowUntyped = false)
                : type(type), pattern(pattern), operandProbe(operandProbe), allowUntyped(allowUntyped) {}
        };

        static inline Expected fixedType(ID type) { return {type, type}; }
        static inline Expected unboundOperand() { return {deferred, deferred, false, true}; }
        bool operandNeedsContext = false;

        inline ID bindingType(ID type, bool mut) {
            return mut ? result.table.wrap(TypeForm::Mutable, type) : result.table.valueType(type);
        }

        inline Expected bindingType(Expected value, bool mut) {
            return {bindingType(value.type, mut), bindingType(value.pattern, mut)};
        }

        ID returnType = deferred;
        ID returnPattern = deferred;
        std::optional<Expected> yielding{};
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
            bool continues = false;
        };
        std::vector<ControlFrame> controls;
        enum struct ExpressionUse;
        std::optional<SourceRange> operatorOperandRange;
        using OperatorOperandKey = std::tuple<FileID, std::size_t, std::size_t, ExpansionPath, ExpressionUse, bool, bool, bool, bool>;
        std::map<OperatorOperandKey, ID> checkedOperandOperators;
        std::vector<std::optional<SourceRange>> operandExits;

        struct OperatorOperandScope {
            TypeChecker& checker;
            std::optional<SourceRange> previous;
            std::map<OperatorOperandKey, ID> saved;
            std::size_t firstExit;
            bool owns = false;
            OperatorOperandScope(TypeChecker& checker, SourceRange range) : checker(checker), firstExit(checker.operandExits.size()) {
                const auto outer = checker.operatorOperandRange;
                if (outer && range.file == outer->file && range.begin >= outer->begin && range.end <= outer->end) return;
                owns = true;
                previous = std::exchange(checker.operatorOperandRange, range);
                saved.swap(checker.checkedOperandOperators);
            }
            ~OperatorOperandScope() {
                if (!owns) return;
                checker.operatorOperandRange = previous;
                saved.swap(checker.checkedOperandOperators);
                checker.operandExits.resize(firstExit);
            }
        };

        bool reachable = true;
        bool mayReturn = false;
        std::vector<Diagnostic> discardedWarnings;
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
            if (current != frame) return {};
            // Determining whether the guard is runtime-dependent can itself
            // need the guards of other address-taken bindings.
            checkEvaluation(ast(file).exprs[expr.index].source);
            constantCallers.push_back({current, currentID, &local});
            if (runtimeInput(file, expr)) {
                constantCallers.pop_back();
                return {};
            }
            // Inspect a later guard in its lexical environment. Keep its temporary
            // expression records separate from those of the normal statement walk.
            FunctionInstance evaluation{ast(file).exprs[expr.index].source, {}, {}, {}, {}};
            if (frame) evaluation.owner = frame->owner;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.back().bindings = &callerScope;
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
        std::set<Site> unreachableWarnings;
        std::map<FileID, std::vector<std::optional<bool>>> literalSubtrees;
        std::map<FileID, std::vector<const NameUse*>> parameterUses;
        std::map<FileID, std::vector<std::size_t>> aliasUses;
        struct TypeAlias {
            std::optional<GenericFunction> parameters;
            std::map<std::vector<ID>, ID> targets;
        };
        std::vector<Site> activeTypeAliases;
        std::set<Site> cyclicTypeAliases;
        struct Scope {
            std::map<Site, TypeAlias> aliases;
            std::map<Site, ID> bindings;
            std::map<Site, ID> syntaxTypes;
            std::map<Key, ID> declared;
            std::set<Key> active;
            std::set<Key> initialized;
            std::map<Site, ID> bindingPatterns;
            std::map<std::tuple<FileID, std::size_t, ExpansionPath>, ID> expressionPatterns, applicationPatterns;
        };
        Scope global, local;
        FunctionInstance* current = nullptr;
        FunctionInstance* expansionOwner = nullptr;
        ExpansionPath expansionPath;
        std::size_t expandedInstances = 0;
        std::set<ID> packParameters;
        std::set<Site> runtimePackBindings;

        inline auto patternSite(FileID file, std::size_t index) const {
            return std::tuple{file, index, current == expansionOwner ? expansionPath : ExpansionPath{}};
        }

        inline TypedExpansion* activeExpansion(SourceRange at) {
            if (!current || current != expansionOwner || expansionPath.empty() || !current->contains(at)) return nullptr;
            return &current->expansions[expansionPath];
        }
        bool checkingDefinitions = false;
        bool recordingAliasApplications = false;
        std::size_t currentID = 0;
        std::map<Site, GenericFunction> generics, typeParameters;
        std::set<Site> visitedParameterLists;
        std::map<ID, SourceRange> instantiationSites;
        struct InstantiationLimit {
            Diagnostic diagnostic;
        };
        std::size_t instanceCount = 0;

        inline void countInstance(SourceRange at) {
            if (instanceCount == InstantiationLimits::count)
                throw InstantiationLimit{{"type.instantiation-count", "This program requires more than 65,536 function and named type instantiations.", at}};
            ++instanceCount;
        }

        inline Diagnostic depthDiagnostic(SourceRange at, std::string context = {}) const {
            return {
                .code = "type.instantiation-depth",
                .message = "Instantiations are nested more than " + std::to_string(maxInstantiationDepth) + " levels deep.",
                .range = at,
                .context = std::move(context),
                .help = "Use `--instantiation-depth` to raise the limit."
            };
        }

        inline std::optional<Diagnostic> evaluationLimit(SourceRange at) const {
            if (constantCallers.size() >= maxInstantiationDepth)
                return depthDiagnostic(at);
            if (!InstantiationLimits::stackAvailable())
                return Diagnostic{"type.instantiation-depth", "The compiler has insufficient stack space for another nested instantiation.", at};
            return {};
        }

        inline void checkEvaluation(SourceRange at) const {
            if (auto limit = evaluationLimit(at)) throw InstantiationLimit{std::move(*limit)};
        }

        struct TypeExpansion {
            ID owner;
            SourceRange site;
        };
        struct TypeParent {
            ID owner;
            std::size_t depth;
        };
        std::map<ID, TypeParent> typeParents;
        std::set<Site> depthErrors;
        std::set<ID> evaluatingDup;
        std::set<Site> circularDup;
        std::map<std::pair<Site, std::vector<ID>>, std::size_t> instanceIDs;

        struct EvaluationScope {
            FunctionInstance* instance;
            std::size_t id;
            Scope* bindings;
        };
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
            const auto at = ast(file).exprs[id.index].source;
            if (auto* expansion = activeExpansion(at)) return expansion->expressions[id.index];
            return result.expression(at, id, current);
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
                if (base) {
                    const auto& field = fieldBinding(*it);
                    auto name = result.table.addressNames.at(*base) + "." + std::string(field.name ? interner.text(field.name->symbol) : std::string_view{"..."});
                    base->path.push_back(it - fields->fields.begin());
                    result.table.addressNames.try_emplace(*base, std::move(name));
                }
                return base;
            }
            if (const auto* item = std::get_if<IndexExpr>(&syntax); item && !item->slice) {
                const auto& container = result.table[record(file, item->operand).type];
                const auto position = record(file, item->index).constantBits;
                if (container.form != TypeForm::Array || !container.length || !position || *position >= *container.length) return {};
                auto base = staticPlace(file, item->operand);
                if (base) {
                    auto name = result.table.addressNames.at(*base) + "[" + std::to_string(*position) + "]";
                    base->path.push_back(*position);
                    result.table.addressNames.try_emplace(*base, std::move(name));
                }
                return base;
            }
            const auto* ref = identity(use(file, id));
            if (!ref || !std::holds_alternative<VariableDecl>(ast(ref->file).decls[ref->declaration.index].syntax)) return {};
            StaticAddress address{{ref->file, ref->declaration.index, ref->declarator}, result.table.valueType(declarationType(*ref))};
            const auto& declaration = std::get<VariableDecl>(syntaxOf(*ref));
            const auto& name = declaration.declarators[ref->declarator].name;
            result.table.addressNames.try_emplace(address, name ? interner.text(name->symbol) : std::string_view{"..."});
            return address;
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

        inline std::optional<GenericFunction> parameterPattern(Site owner, const ComptimeParameterList& list, std::map<Site, ID>* bindings = nullptr) {
            GenericFunction generic;
            // Each constraint sees all parameters declared before it.
            const auto append = [&](const SpelledName& name, SemanticType shape) {
                const auto id = result.table.intern(std::move(shape));
                generic.parameters.push_back(id);
                const Site site{name.at.source.file, name.at.source.begin};
                global.bindings.emplace(site, id);
                if (bindings) bindings->emplace(site, id);
                if (list.items[generic.parameters.size() - 1].pack) packParameters.insert(id);
            };
            for (const auto& param : list.items) {
                if (!param.name) return {};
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
            if ((use.target.kind == "comptime-parameter" || use.target.kind == "pack") && !bindings.contains({at.file, at.begin})) return global.bindings;
            return bindings;
        }

        inline ID specializeMember(ID value, std::optional<ID> owner, std::optional<ID> trait) {
            if (owner) {
                const auto arguments = implementationArguments.find(result.table.valueType(*owner));
                if (arguments != implementationArguments.end()) {
                    if (const auto binding = arguments->second.find(value); binding != arguments->second.end())
                        value = binding->second;
                }
                value = specializeType(*owner, value);
            }
            if (trait && !result.table[*trait].parts.empty())
                value = substitute(traitParameters.at(*result.table[*trait].declaration), value, result.table[*trait].parts);
            return value;
        }

        inline ID specializeBinding(ID value, SourceRange at) {
            if (!current || !current->contains(at)) return value;
            return specializeMember(value, current->owner, current->trait);
        }

        inline const NameUse* operandName(FileID file, TypeOrExpr operand) const {
            if (const auto* id = std::get_if<TypeID>(&operand)) return use(file, *id);
            return use(file, ungroup(file, std::get<ExprID>(operand)));
        }

        inline std::optional<std::size_t> selectedPackElement(const NameUse& use) const {
            if (expansionOwner != current || !use.expansion) return {};
            for (const auto& [boundary, element] : expansionPath)
                if (boundary == use.expansion->begin) return element;
            return {};
        }

        inline ID packBinding(const NameUse* use, bool whole = false) {
            if (!use || use->target.kind != "pack" || !use->target.binding) return deferred;
            const auto at = *use->target.binding;
            const auto& bindings = lexicalBindings(*use);
            const auto found = bindings.find({at.file, at.begin});
            if (found == bindings.end()) return deferred;
            const auto value = specializeBinding(found->second, use->range);
            if (!whole && result.table[value].form == TypeForm::Pack)
                if (const auto selected = selectedPackElement(*use); selected && *selected < result.table[value].parts.size())
                    return result.table[value].parts[*selected];
            return value;
        }

        bool readingPackPattern = false;
        inline bool runtimePacks(const Parameters& parameters) const {
            return std::ranges::any_of(parameters.items, &Parameter::pack);
        }

        struct ExpansionFrame {
            ExpansionPath path;
        };

        template<typename Action>
        inline decltype(auto) inExpansion(const ExpansionFrame& frame, Action action) {
            struct Restore {
                TypeChecker& checker;
                FunctionInstance* owner;
                ExpansionPath path;
                ~Restore() {
                    checker.expansionOwner = owner;
                    checker.expansionPath = std::move(path);
                }
            } restore{*this, std::exchange(expansionOwner, current), std::exchange(expansionPath, frame.path)};
            return action();
        }

        inline SourceRange operandRange(FileID file, TypeOrExpr operand) const {
            if (const auto* expr = std::get_if<ExprID>(&operand)) return ast(file).exprs[expr->index].source;
            return ast(file).types[std::get<TypeID>(operand).index].source;
        }

        inline ExpansionFrame expansionContext() const {
            return current == expansionOwner ? ExpansionFrame{expansionPath} : ExpansionFrame{};
        }

        inline const NameIndex::TypeMembers* expandedFieldPack(FileID file, const NameUse& name) {
            const auto fields = [&](const auto* path) -> const NameIndex::TypeMembers* {
                if (!path) return nullptr;
                const auto subject = reflectionBase(file, path->base);
                if (!subject) return nullptr;
                const auto owner = reflectionType(file, *subject);
                if (!concreteType(owner)) return nullptr;
                const auto* members = membersOf(owner);
                if (members && !members->enumeration) return members;
                fail(name.range, "type.fields-reflection", "The `fields` item requires a compound type.");
                return nullptr;
            };
            if (const auto* expr = std::get_if<ExprID>(&name.node))
                return fields(std::get_if<PathExpr>(&ast(file).exprs[expr->index].syntax));
            if (const auto* type = std::get_if<TypeID>(&name.node))
                return fields(std::get_if<PathType>(&ast(file).types[type->index].syntax));
            return nullptr;
        }

        inline std::optional<std::vector<ExpansionFrame>> expand(SourceRange at) {
            const auto& bindings = names.at(at.file);
            const auto participating = bindings.expansionUses.find(at.begin);
            if (participating == bindings.expansionUses.end()) {
                fail(at, "type.pack-expansion", "This expansion must select at least one pack element.");
                return {};
            }
            const auto outer = expansionContext();
            std::optional<std::size_t> length;
            std::set<SourceRange> counted;
            for (const auto i : participating->second) {
                const auto& name = bindings.uses[i];
                if (!counted.insert(name.target.binding.value_or(name.range)).second) continue;
                std::size_t size = 0;
                if (name.target.kind == "reflection-pack") {
                    const auto* members = expandedFieldPack(at.file, name);
                    if (!members) return {};
                    size = members->fields.size();
                } else {
                    const auto pack = packBinding(&name, true);
                    if (result.table[pack].form != TypeForm::Pack) return {};
                    size = result.table[pack].parts.size();
                }
                if (length && *length != size) {
                    const auto site = current && current->callSite ? *current->callSite : at;
                    fail(site, "type.pack-length", "Packs in a synchronized expansion must have the same length.", {},
                        site == at ? std::vector<DiagnosticRelated>{} : std::vector<DiagnosticRelated>{{at, "Synchronized expansion"}});
                    return {};
                }
                length = size;
            }
            if (!length) return {};
            if (outer.path.size() >= maxInstantiationDepth) throw InstantiationLimit{depthDiagnostic(at)};
            if (*length > InstantiationLimits::count || expandedInstances > InstantiationLimits::count - *length)
                throw InstantiationLimit{{"type.instantiation-count", "Pack expansion exceeds 65,536 instantiated items.", at}};
            expandedInstances += *length;
            std::vector<ExpansionFrame> frames;
            if (*length == 0 && !checkingDefinitions) {
                if (current && current->contains(at)) current->emptyExpansions.insert(at.begin);
                else result.files.at(at.file).emptyExpansions.insert(at.begin);
            }
            frames.reserve(*length);
            for (std::size_t i = 0; i < *length; ++i)
                frames.emplace_back(outer).path.emplace_back(at.begin, i);
            return frames;
        }

        inline ID packLength(FileID file, TypeOrExpr base, const PathSegment& segment, TypedExpression* checked) {
            const auto* name = operandName(file, base);
            if (!name || name->target.kind != "pack" || name->expansion || !segment.name) return deferred;
            if (interner.text(segment.name->symbol) != "len")
                return fail(segment.name->at.source, "type.pack-item", "A parameter pack only has the item `len`.");
            const auto pack = packBinding(name, true);
            if (result.table[pack].form != TypeForm::Pack) return deferred;
            const auto usize = result.table.primitive("usize");
            if (checked) {
                checked->builtin = "pack-length";
                // Definition signatures omit runtime pack elements. Their size
                // is unresolved even though the placeholder has no elements.
                const Site binding{name->target.binding->file, name->target.binding->begin};
                if (!checkingDefinitions || !runtimePackBindings.contains(binding))
                    checked->constantBits = result.table[pack].parts.size();
            }
            return usize;
        }

        inline ID packElementPattern(FileID file, ID pack, ExprID bound) {
            const auto array = arrayType(file, pack, bound);
            if (array.index <= inferred.index) return array;
            auto shape = result.table[array];
            shape.form = TypeForm::PackElement;
            shape.packIndexSource = ast(file).exprs[bound.index].source;
            return result.table.intern(std::move(shape));
        }

        inline bool namesTypePack(const NameUse& name) const {
            if (name.target.kind != "pack" || !name.target.binding) return false;
            const Site site{name.target.binding->file, name.target.binding->begin};
            if (runtimePackBindings.contains(site)) return false;
            const auto pattern = global.bindings.find(site);
            return pattern != global.bindings.end() && result.table[pattern->second].form == TypeForm::Parameter;
        }

        inline std::optional<std::size_t> packIndex(FileID file, const IndexExpr& index, ID pack) {
            const auto at = ast(file).exprs[index.index.index].source;
            const auto usize = result.table.primitive("usize");
            const auto value = constantExpression(file, index.index, fixedType(usize));
            if (value == error) return {};
            const auto bits = record(file, index.index).constantBits;
            if (index.slice || !bits || !result.table[value].name.starts_with('u')) {
                fail(at, "type.pack-index", "A parameter pack index must be an unsigned compile-time value.");
                return {};
            }
            if (*bits >= result.table[pack].parts.size()) {
                fail(at, "type.pack-index", "The index is outside this parameter pack.");
                return {};
            }
            return static_cast<std::size_t>(*bits);
        }

        inline ID valueBinding(const NameUse* use) {
            if (use && use->target.kind == "pack") {
                const auto value = packBinding(use);
                return result.table[value].form == TypeForm::ValueArgument ? value : deferred;
            }
            if (!use || (use->target.kind != "comptime-parameter" && use->target.kind != "loop-variable") || !use->target.binding) return deferred;
            const auto at = *use->target.binding;
            const auto& bindings = lexicalBindings(*use);
            auto it = bindings.find({at.file, at.begin});
            if (it == bindings.end()) return deferred;
            const auto value = specializeBinding(it->second, use->range);
            const auto form = result.table[value].form;
            return form == TypeForm::ValueParameter || form == TypeForm::ValueArgument ? value : deferred;
        }

        bool needConstant = false;
        bool shortCircuited = false;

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
            std::optional<ID> trait,
            bool expanded = false
        ) {
            const auto& pattern = result.table[generic.parameters[slot]];
            const auto* expr = std::get_if<ExprID>(&operand);
            const auto at = expr ? ast(file).exprs[expr->index].source : ast(file).types[std::get<TypeID>(operand).index].source;
            if (pattern.form != TypeForm::ValueParameter) {
                const auto type = traitKindParameters.contains(generic.parameters[slot]) ? traitOperand(file, operand) : typeArgument(file, operand);
                if (expanded && !checkingDefinitions && type.index > inferred.index)
                    if (auto* frame = activeExpansion(at)) frame->comptimeTypes.insert_or_assign(at.begin, type);
                return type;
            }
            const auto want = specializeMember(substitute(generic, pattern.parts.front(), arguments), owner, trait);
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
            // An alias may use an expression such as N + 1 as an argument.
            // Evaluate it when the surrounding alias arguments are known.
            if (!activeTypeAliases.empty() && hasUnboundArgument(at)) return deferred;
            return fail(ast(file).exprs[expr->index].source, "type.comptime-value", "The argument must be known at compile time.");
        }

        std::set<Site> evaluatingDefaults;

        inline ValueSpelling literalSpelling(FileID file, TypeOrExpr operand) const {
            const auto* id = std::get_if<ExprID>(&operand);
            if (!id) return {};
            const auto& syntax = ast(file).exprs[ungroup(file, *id).index].syntax;
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax); literal && literal->tokenKind == TokenKind::String)
                return {std::string(interner.text(literal->spelling))};
            return {};
        }

        inline ID defaultArgument(const ComptimeParameterList& list, const GenericFunction& generic, const std::vector<ID>& arguments, std::size_t slot, std::optional<ID> owner = {}, std::optional<ID> trait = {}, ValueSpelling* spelling = nullptr) {
            const auto offset = arguments.size() - list.items.size();
            const auto& parameter = list.items[slot - offset];
            if (parameter.defaults.empty()) return parameter.pack ? result.table.pack({}) : deferred;
            const auto at = parameter.at.source;
            if (!evaluatingDefaults.emplace(at.file, at.begin).second)
                return fail(at, "type.declaration-cycle", "This compile-time argument depends on its own default.");
            checkEvaluation(at);
            FunctionInstance evaluation{parameter.at.source, {}, {}, {}, {}};
            evaluation.owner = owner;
            evaluation.trait = trait;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            for (std::size_t i = offset; i < slot; ++i) {
                const auto name = list.items[i - offset].name->at.source;
                local.bindings.emplace(Site{name.file, name.begin}, arguments[i]);
            }
            ID value = deferred;
            if (!parameter.pack) {
                value = comptimeArgument(at.file, parameter.defaults.front(), generic, arguments, slot, owner, trait);
                if (spelling) *spelling = literalSpelling(at.file, parameter.defaults.front());
            }
            else {
                std::vector<ID> elements;
                for (const auto& operand : parameter.defaults) {
                    value = comptimeArgument(at.file, operand, generic, arguments, slot, owner, trait);
                    if (value.index <= inferred.index) break;
                    elements.push_back(value);
                    if (spelling) spelling->elements.push_back(literalSpelling(at.file, operand));
                }
                if (elements.size() == parameter.defaults.size()) value = result.table.pack(std::move(elements));
            }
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
            if (const auto* visibility = std::get_if<TopLevelVisibilityDecl>(&syntax)) {
                collectGeneric(file, visibility->declaration);
                return;
            }
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            if (!fn || !fn->name) return;
            if (fn->comptimeParameters) collectParameters({file, id.index}, *fn->comptimeParameters, generics);
            else if (runtimePacks(fn->parameters)) generics.try_emplace(Site{file, id.index});
        }

        inline void checkInstance(std::size_t instanceID) {
            if (result.forwarding.contains(instanceID)) return;
            auto& instance = result.instances[instanceID];
            const auto& declaration = ast(instance.source.file).decls[instance.declaration.index].syntax;
            if (std::holds_alternative<VariableDecl>(declaration) || std::holds_alternative<FieldDecl>(declaration)) return;
            if (const auto use = instanceUses.find(instanceID); use != instanceUses.end()) instance.callSite = use->second;
            else if (instance.owner) {
                if (const auto use = instantiationSites.find(*instance.owner); use != instantiationSites.end()) instance.callSite = use->second;
            }
            current = &instance;
            currentID = instanceID;
            const auto file = instance.source.file;
            const auto firstDiagnostic = result.diagnostics.size();
            if (instance.defaultMethod) {
                const std::vector<ID> arguments(instance.arguments.begin() + 2, instance.arguments.end());
                defaultBody({file, instance.declaration}, arguments);
                specializeDefault(instance);
            }
            else if (instance.owner) {
                if (std::holds_alternative<FunctionDecl>(declaration) || std::holds_alternative<OperatorDecl>(declaration)) {
                    const auto& params = methodParameters({file, instance.declaration});
                    if (params) {
                        const auto offset = instance.arguments.size() - params->items.size();
                        for (std::size_t i = 0; i < params->items.size(); ++i) bind(params->items[i].name, fixedType(instance.arguments[offset + i]));
                    }
                }
                if (const auto* fn = std::get_if<FunctionDecl>(&declaration)) {
                    functionBody(file, *fn, instance.signature);
                }
                else if (const auto* op = std::get_if<OperatorDecl>(&declaration)) {
                    const auto& parts = result.table[instance.signature].parts;
                    if (!parts.empty()) {
                        if (op->operation.spelling && interner.text(*op->operation.spelling) == "if" && parts.front() != result.table.primitive("bool"))
                            fail(op->operation.at.source, "type.condition-result", "`op if` must return `bool`.");
                        if (op->comptimeParameters || op->condition) validateIndex({file, instance.declaration}, *instance.owner, instance.signature);
                        if (op->body) callableBody(file, *op, parts);
                    }
                }
                else {
                    const auto& d = std::get<DestructorDecl>(declaration);
                    bind(d.receiver, bindingType({*instance.owner, ownerPattern(*instance.owner)}, d.mutableReceiver));
                    const auto saved = std::exchange(returnType, result.table.primitive("void"));
                    statement(file, d.body, returnType);
                    returnType = saved;
                }
            }
            else {
                const auto& fn = std::get<FunctionDecl>(declaration);
                if (fn.comptimeParameters)
                    for (std::size_t i = 0; i < fn.comptimeParameters->items.size(); ++i)
                        bind(fn.comptimeParameters->items[i].name, fixedType(instance.arguments[i]));
                functionBody(file, fn, instance.signature);
            }
            if (result.diagnostics.size() > firstDiagnostic) annotateInstanceDiagnostics(instanceID, firstDiagnostic);
            current = nullptr;
            local = {};
        }

        // Check editor definitions in a private copy of the checker. The
        // parameters remain symbolic, and neither its diagnostics nor the
        // additional instances become part of the executable program.
        inline void checkDefinitions(GenericDefinitions& definitions) try {
            checkingDefinitions = true;
            for (auto& [file, types] : result.files) types.aliasApplications.clear();
            result.checkedBranches.clear();
            for (const auto& [file, input] : index.files) {
                for (std::size_t i = 0; i < input->ast.decls.size(); ++i) {
                    const auto& node = input->ast.decls[i];
                    const auto* fn = std::get_if<FunctionDecl>(&node.syntax);
                    const auto* op = std::get_if<OperatorDecl>(&node.syntax);
                    if ((!fn || !fn->name || !fn->body) && (!op || !op->result || !op->body)) continue;
                    const auto& params = fn ? fn->comptimeParameters : op->comptimeParameters;
                    const auto enclosing = owners.find({file, i});
                    std::optional<ID> owner;
                    if (enclosing != owners.end()) {
                        const auto site = enclosing->second;
                        const auto args = typeParameters.find(site);
                        if (args != typeParameters.end()) {
                            const auto& declaration = ast(site.first).decls[site.second].syntax;
                            const auto* record = std::get_if<TypeDecl>(&declaration);
                            const auto& name = record ? record->name : std::get<EnumDecl>(declaration).name;
                            if (!name) continue;
                            auto pattern = result.table[nominal({site.first, DeclID{site.second}}, *name)];
                            pattern.parts = args->second.parameters;
                            owner = result.table.intern(std::move(pattern));
                        }
                        else if (params) owner = ownerType(file, DeclID{i});
                        else continue;
                    }
                    else if (!params) continue;

                    std::vector<ID> arguments = owner ? result.table[*owner].parts : std::vector<ID>{};
                    if (params) {
                        const auto ownArguments = generics.find({file, i});
                        if (ownArguments != generics.end()) arguments.append_range(ownArguments->second.parameters);
                        else if (op) {
                            const auto pattern = methodPattern({file, DeclID{i}});
                            if (!pattern) continue;
                            arguments.append_range(pattern->parameters);
                        }
                        else continue;
                    }
                    const auto slot = result.instances.size();
                    auto& frame = result.instances.emplace_back(FunctionInstance{node.source, DeclID{i}, std::move(arguments), {}, {}});
                    frame.owner = owner;

                    try {
                        current = &frame;
                        currentID = slot;
                        frame.signature = signature(file, fn ? fn->result : *op->result, fn ? fn->parameters : op->parameters,
                            TypeForm::Closure, owner.value_or(deferred));
                        if (frame.signature.index > inferred.index) {
                            checkInstance(slot);
                            definitions.bodies.push_back(slot);
                        }
                        current = nullptr;
                        local = {};
                    } catch (const InstantiationLimit&) {
                        // A speculative check must not stop ordinary editor analysis.
                        definitions.types = std::move(result);
                        return;
                    }
                }
            }
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                duplication(id);
                const auto* members = membersOf(id);
                if (!members || result.table[id].parts.empty()) continue;
                if (members->enumeration && concreteType(id) && !result.enums.contains(id))
                    for (auto ref : members->blocks) checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
            }
            definitions.types = std::move(result);
        } catch (const InstantiationLimit&) {
            definitions.bodies.clear();
        }

        inline void annotateInstanceDiagnostics(std::size_t instanceID, std::size_t firstDiagnostic) {
            const auto& instance = result.instances[instanceID];
            const auto context = instance.diagnosticContext(ast(instance.source.file), result.table, interner);
            if (context.empty()) return;
            const auto site = instance.callSite;
            std::optional<SourceRange> operatorSite;
            for (auto i = firstDiagnostic; i < result.diagnostics.size(); ++i) {
                auto& diagnostic = result.diagnostics[i];
                if (!instance.contains(diagnostic.range)) continue;
                instance.annotate(diagnostic, context);
                if (!operatorSite && diagnostic.code == "type.binary-operator") operatorSite = diagnostic.range;
            }
            if (!instance.owner && site && operatorSite)
                fail({
                    .code = "type.instantiation",
                    .message = "An operator required by this instantiation is unavailable.",
                    .range = *site,
                    .related = {{*operatorSite, "Required operator"}},
                    .context = context
                });
        }

        inline const AST& ast(FileID file) const { return index.files.at(file)->ast; }
        inline ID fail(Diagnostic diagnostic) {
            const auto at = diagnostic.range;
            if (!index.files.at(at.file)->hasError(at)) {
                if (
                    (!activeTypeAliases.empty() || (current && current->trait))
                    && std::ranges::any_of(
                        result.diagnostics,
                        [&](const Diagnostic& d) {
                            return d.range.file == at.file && d.range.begin == at.begin && d.range.end == at.end
                                && d.code == diagnostic.code && d.message == diagnostic.message;
                        }
                    )
                ) return error;
                result.diagnostics.push_back(std::move(diagnostic));
            }
            return error;
        }
        inline ID fail(SourceRange at, std::string code, std::string message, std::string help = {}, std::vector<DiagnosticRelated> related = {}) {
            return fail({.code = std::move(code), .message = std::move(message), .range = at, .related = std::move(related), .help = std::move(help)});
        }
        inline std::vector<DiagnosticRelated> distinctTypeSites(ID expected, ID actual) const {
            const auto& from = result.table[actual];
            const auto& to = result.table[expected];
            if (from.declaration && to.declaration && from.declaration != to.declaration)
                return {{typeDeclarationSite(declarationOf(expected)), "Expected type declared here"},
                    {typeDeclarationSite(declarationOf(actual)), "Actual type declared here"}};
            for (std::size_t i = 0; i < std::min(from.parts.size(), to.parts.size()); ++i) {
                auto sites = distinctTypeSites(to.parts[i], from.parts[i]);
                if (!sites.empty()) return sites;
            }
            return {};
        }

        inline ID mismatch(SourceRange at, ID expected, ID actual) {
            const auto wanted = result.table.spelling(expected);
            const auto provided = result.table.spelling(actual);
            return fail(at, "type.mismatch", typeMismatch(wanted, provided), {},
                wanted == provided ? distinctTypeSites(expected, actual) : std::vector<DiagnosticRelated>{});
        }

        inline void bind(const std::optional<SpelledName>& name, Expected value) {
            if (!name) return;
            const auto at = name->at.source;
            const Site site{at.file, at.begin};
            auto& state = scope(at);
            if (state.bindings.emplace(site, value.type).second) {
                if (value.pattern != value.type) state.bindingPatterns.emplace(site, value.pattern);
                auto* expansion = activeExpansion(at);
                auto& declarations = expansion ? expansion->declarations
                    : current && current->contains(at) ? current->declarations : result.files.at(at.file).declarations;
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
            ref = index.graph.blockOwner(ref);
            std::string spelling(interner.text(name.symbol));
            auto ancestor = module;
            while (index.graph.modules[ancestor.index].parent) {
                const auto& part = index.graph.modules[ancestor.index];
                spelling = std::string(interner.text(*part.name)) + ":" + spelling;
                ancestor = *part.parent;
            }
            return result.table.intern({TypeForm::Nominal, std::move(spelling), {}, {}, Site{ref.file, ref.declaration.index}});
        }

        inline bool writtenMutableType(FileID file, TypeID id) const {
            const auto& syntax = ast(file).types[id.index].syntax;
            if (const auto* group = std::get_if<GroupType>(&syntax)) return writtenMutableType(file, group->type);
            const auto* qualifier = std::get_if<QualifierType>(&syntax);
            return qualifier && interner.text(qualifier->qualifier) == "!";
        }

        inline bool callableMutableType(FileID file, TypeID id) const {
            std::set<Site> aliases;
            for (;;) {
                const auto& syntax = ast(file).types[id.index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) {
                    id = group->type;
                    continue;
                }
                if (const auto* qualifier = std::get_if<QualifierType>(&syntax))
                    return interner.text(qualifier->qualifier) == "!";
                const auto* ref = identity(use(file, id));
                if (!ref) return false;
                const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
                if (!alias || alias->trait || !aliases.emplace(ref->file, ref->declaration.index).second) return false;
                file = ref->file;
                id = alias->target;
            }
        }

        inline bool callableMutableType(FileID file, ExprID id) const {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) return callableMutableType(file, wrapped->type);
            const auto* postfix = std::get_if<PostfixExpr>(&syntax);
            if (postfix) return interner.text(postfix->operation) == "!";
            const auto* ref = identity(use(file, id));
            const auto* alias = ref ? std::get_if<AliasDecl>(&syntaxOf(*ref)) : nullptr;
            return alias && !alias->trait && callableMutableType(ref->file, alias->target);
        }

        inline bool mutableParameter(FileID file, const Parameter& param) const {
            return param.receiver ? param.mutableReceiver : param.type && writtenMutableType(file, *param.type);
        }

        inline ID signature(FileID file, TypeID returns, const Parameters& params, TypeForm form, ID receiverType = deferred, bool writtenType = false) {
            if (receiverType != deferred) for (const auto& p : params.items)
                    if (p.receiver) bind(p.name, bindingType({receiverType, ownerPattern(receiverType)}, p.mutableReceiver));
            SemanticType shape{form, {}, {type(file, returns)}};
            if (valueTypeAt(shape.parts.front(), ast(file).types[returns.index].source) == error) return error;
            if (result.table.inferredArray(shape.parts.front())) return fail(ast(file).types[returns.index].source, "type.array-length", "A return type needs a fixed array length.");
            for (const auto& param : params.items) {
                if (!param.type && !param.receiver) return deferred;
                const auto pack = std::exchange(readingPackPattern, param.pack);
                const auto parameter = param.receiver ? receiverType : type(file, *param.type);
                readingPackPattern = pack;
                if (param.receiver && parameter == deferred) return deferred;
                if (result.table.inferredArray(parameter)) return fail(param.at.source, "type.array-length", "A runtime parameter needs a fixed array length.");
                if (!param.receiver && valueTypeAt(parameter, param.at.source) == error) return error;
                const bool mut = writtenType && param.type ? callableMutableType(file, *param.type) : mutableParameter(file, param);
                if (writtenType && param.transfer && mut)
                    return fail(param.at.source, "type.callable-transfer-mutability", "A transfer parameter type cannot have a top-level !.");
                shape.parts.push_back(bindingType(parameter, !param.transfer && mut));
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

        inline ID internType(SemanticType shape, SourceRange at) {
            const auto before = result.table.entries.size();
            const auto id = result.table.intern(std::move(shape));
            if (id.index == before && concreteType(id)) countInstance(at);
            return id;
        }

        // A pointer or slice ends the by-value layout walk, but its element
        // will still be visited by the type table sweep. Keep that ancestry
        // across visits, counting only new instances of the same declaration.
        inline ID instantiateComponent(SemanticType shape, const TypeExpansion& expansion) {
            auto& table = result.table;
            if (auto it = table.ids.find(shape); it != table.ids.end()) return it->second;
            const auto declaration = *shape.declaration;
            if (depthErrors.contains(declaration)) return error;
            std::size_t depth = 1;
            for (auto parent = expansion.owner;;) {
                const auto it = typeParents.find(parent);
                if (table[parent].declaration == declaration) {
                    depth += it == typeParents.end() ? 1 : it->second.depth;
                    if (depth > maxInstantiationDepth) {
                        depthErrors.insert(declaration);
                        return fail(depthDiagnostic(expansion.site, "In type " + diagnosticCode(shape.name + "<...>") + "."));
                    }
                    break;
                }
                if (it == typeParents.end()) break;
                parent = it->second.owner;
            }
            const auto id = internType(std::move(shape), expansion.site);
            typeParents.emplace(id, TypeParent{expansion.owner, depth});
            return id;
        }

        inline ID substitute(const GenericFunction& generic, ID pattern, const std::vector<ID>& arguments, const TypeExpansion* expansion = nullptr) {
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
                const auto bound = substitute(generic, *shape.lengthParameter, arguments, expansion);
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
                    argument = substitute(generic, argument, arguments, expansion);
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
            const bool callable = shape.form == TypeForm::Closure || shape.form == TypeForm::Function;
            for (std::size_t i = 0; i < shape.parts.size(); ++i) {
                auto& part = shape.parts[i];
                part = substitute(generic, part, arguments, expansion);
                if (part == TypeTable::deferred || part == TypeTable::error) return part;
                // The signature already records which parameters were declared mutable.
                if (callable && i != 0 && table[original.parts[i]].form != TypeForm::Mutable) part = table.valueType(part);
            }
            for (std::size_t i = 0; i < shape.captures.size(); ++i) {
                auto& capture = shape.captures[i];
                capture = substitute(generic, capture, arguments, expansion);
                if (capture == TypeTable::deferred || capture == TypeTable::error) return capture;
                if (table[original.captures[i]].form != TypeForm::Mutable) capture = table.valueType(capture);
            }
            if (shape.form == TypeForm::PackElement && table[shape.parts.front()].form == TypeForm::Pack && shape.length) {
                const auto& elements = table[shape.parts.front()].parts;
                if (*shape.length < elements.size()) return elements[*shape.length];
                return fail(*shape.packIndexSource, "type.pack-index", "The index is outside this parameter pack.");
            }
            if (shape == original) return pattern;
            if (shape.form == TypeForm::Nominal && shape.declaration) {
                if (expansion) return instantiateComponent(std::move(shape), *expansion);
                const auto [file, decl] = *shape.declaration;
                const auto at = instantiationSites.find(pattern);
                return internType(std::move(shape), at == instantiationSites.end() ? ast(file).decls[decl].source : at->second);
            }
            return table.intern(std::move(shape));
        }

        inline ID specializeType(ID owner, ID pattern, std::optional<SourceRange> site = {}) {
            const auto& shape = result.table[owner];
            if (shape.parts.empty() || !shape.declaration || !typeParameters.contains(*shape.declaration)) return pattern;
            const auto& generic = typeParameters.at(*shape.declaration);
            if (!site) return substitute(generic, pattern, shape.parts);
            const TypeExpansion expansion{owner, *site};
            return substitute(generic, pattern, shape.parts, &expansion);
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
                    if (interner.text(q->qualifier) == "!" && result.table[actual].form != TypeForm::Mutable) {
                        const auto base = writtenPattern(file, q->type, actual);
                        // Substituting void erases a mutable qualifier that is
                        // still significant in the type pattern.
                        return result.table[actual].name == "void" ? result.table.wrap(TypeForm::Mutable, base) : base;
                    }
                    element = q->type;
                }
                if (const auto* array = std::get_if<ArrayType>(&node.syntax); array && result.table[actual].form == TypeForm::Array) {
                    auto shape = result.table[actual];
                    const auto item = writtenPattern(file, array->element, shape.parts.front());
                    if (array->length && dependsOnParameter(ast(file).exprs[array->length->index].source))
                        return arrayType(file, item, *array->length, true);
                    shape.parts.front() = item;
                    return result.table.intern(std::move(shape));
                }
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
                const auto found = local.applicationPatterns.find(patternSite(file, args->at.source.begin));
                if (found != local.applicationPatterns.end()) return found->second;
            }
            return bindingPattern(entry, actual);
        }

        inline ID expressionPattern(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& checked = record(file, id);
            const auto actual = checked.type;
            if (!current || actual.index <= inferred.index) return actual;
            if (const auto it = local.expressionPatterns.find(patternSite(file, id.index)); it != local.expressionPatterns.end()) return it->second;
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                const auto receiver = checked.traitReceiver.value_or(member->operand);
                auto owner = expressionPattern(file, receiver);
                auto concrete = record(file, receiver).type;
                if (member->dereference) {
                    owner = elementPattern(owner);
                    concrete = elementPattern(concrete);
                }
                if (result.table[owner].form != result.table[concrete].form
                    || result.table[owner].declaration != result.table[concrete].declaration) return deferred;
                if (checked.target && checked.receiver.empty()) {
                    if (const auto* field = std::get_if<FieldDecl>(&syntaxOf(*checked.target)))
                        return specializeType(owner, type(checked.target->file, field->type));
                    if (std::holds_alternative<EnumDecl>(syntaxOf(*checked.target))) {
                        const auto& payload = variantItem(*checked.target).payload;
                        if (payload) return specializeType(owner, type(checked.target->file, *payload));
                    }
                }
                if (checked.builtin == "start" || checked.builtin == "end") return elementPattern(owner);
                if (checked.builtin == "ptr") {
                    auto signature = result.table[actual];
                    signature.parts.front() = result.table.wrap(TypeForm::Pointer, result.table[owner].parts.front());
                    return result.table.intern(std::move(signature));
                }
                if (owner != concrete && checked.builtin != "len") return deferred;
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
                }
            }
            if (const auto* index = std::get_if<IndexExpr>(&syntax)) {
                auto owner = expressionPattern(file, index->operand);
                const auto key = expressionPattern(file, index->index);
                if (!index->slice && (key == deferred || result.table[key].form == TypeForm::Parameter)) return deferred;
                if (checked.target && std::holds_alternative<OperatorDecl>(syntaxOf(*checked.target))) {
                    const auto& value = operatorDecl(*checked.target).result;
                    if (owner != record(file, index->operand).type) return deferred;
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
                const auto op = interner.text(post->operation);
                if (op == "??") return elementPattern(operand);
                if (op == "!") return operand;
                return operand == record(file, post->operand).type ? actual : deferred;
            }
            if (const auto* pre = std::get_if<PrefixExpr>(&syntax)) {
                const auto op = interner.text(pre->operation);
                if (op == "*") return elementPattern(expressionPattern(file, pre->operand));
                if (op == "&" && result.table[actual].form == TypeForm::Pointer) {
                    auto element = expressionPattern(file, pre->operand);
                    const auto* access = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, pre->operand).index].syntax);
                    if (access && interner.text(access->operation) == "!") element = result.table.wrap(TypeForm::Mutable, element);
                    return result.table.wrap(TypeForm::Pointer, element);
                }
                const auto operand = expressionPattern(file, pre->operand);
                if (op == "dup") return operand;
                return operand == record(file, pre->operand).type ? actual : deferred;
            }
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                const auto op = interner.text(binary->operation);
                if (op == "&&" || op == "||") return actual;
                // Built-in arithmetic and overload selection can both change
                // when a concrete operand happens to have a numeric type.
                if (expressionPattern(file, binary->left) != record(file, binary->left).type
                    || expressionPattern(file, binary->right) != record(file, binary->right).type) return deferred;
                return actual;
            }
            if (const auto* ctor = std::get_if<ConstructionExpr>(&syntax)) return writtenPattern(file, ctor->constructor, actual);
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
            if (checkingDefinitions && !concreteType(owner)) return method;
            const auto pattern = receiverPattern(file, id, owner);
            if (pattern != owner) local.expressionPatterns[patternSite(file, id.index)] = specializeType(pattern, sig);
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
            checkEvaluation(ast(ref.file).exprs[expr.index].source);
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
                const auto subject = name ? "The condition of " + diagnosticCode(interner.text(name->symbol)) : "The declaration condition";
                result.diagnostics.push_back({
                    "type.declaration-condition",
                    subject + (answer ? " is false for these arguments." : " must be known at compile time."),
                    site,
                    {{at, "Declaration condition", true}}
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
            if (!result.table.containsApplications[id.index]) return !rejectedTypes.contains(id);
            std::set<ID> visited;
            return permittedComponents(id, site, visited);
        }

        inline bool permittedComponents(ID id, SourceRange site, std::set<ID>& visited) {
            if (!visited.insert(id).second) return true;
            const auto& type = result.table[id];
            if (rejectedTypes.contains(id)) return false;
            if (!result.table.containsApplications[id.index]) return true;
            if (type.form == TypeForm::Nominal && !permittedType(id, site)) return false;
            return std::ranges::all_of(type.parts, [&](ID part) { return permittedComponents(part, site, visited); });
        }

        inline void rememberAlias(const NameUse& name, ID value) {
            if (!recordingAliasApplications || value.index <= inferred.index || genericDeclaration(value)) return;
            std::optional<std::size_t> instance;
            if (current) {
                if (!current->contains(name.range)) return;
                if (currentID < result.instances.size() && current == &result.instances[currentID]) instance = currentID;
                // Expanding an alias in a caller does not describe the alias's own definition.
                else if (current->callSite != current->source || activeTypeAliases.empty()) return;
            }
            result.files.at(name.range.file).aliasApplications[name.range.begin].emplace(value, instance);
        }

        inline ID appliedType(FileID file, const NameUse* name, const ComptimeArgumentList& args) {
            if (name && name->target.kind == "CKeywordType")
                return fail(args.at.source, "type.argument-count", "A C keyword type takes no compile-time arguments.");
            const auto* ref = identity(name);
            if (!ref) return deferred;
            const auto value = appliedType(file, *ref, args);
            const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
            if (alias && !alias->trait) rememberAlias(*name, value);
            return value;
        }

        inline bool genericDeclaration(ID id) const {
            const auto& shape = result.table[id];
            if (shape.form == TypeForm::AliasDeclaration) return true;
            if (shape.form != TypeForm::Nominal || !shape.parts.empty() || !shape.declaration) return false;
            const auto& syntax = syntaxOf(declarationOf(id));
            if (const auto* record = std::get_if<TypeDecl>(&syntax)) return record->parameters.has_value();
            const auto* enumeration = std::get_if<EnumDecl>(&syntax);
            return enumeration && enumeration->parameters.has_value();
        }

        inline ID appliedType(FileID file, DeclarationRef ref, const ComptimeArgumentList& args) {
            const auto& node = syntaxOf(ref);
            if (const auto* alias = std::get_if<AliasDecl>(&node)) {
                if (alias->trait) return traitApplication(file, ref, args);
                if (alias->parameters) return applyTypeAlias(file, ref, *alias, args);
                const auto target = declarationType(ref);
                if (target.index <= inferred.index) return target;
                if (genericDeclaration(target)) return appliedType(file, declarationOf(target), args);
                return fail(args.at.source, "type.argument-count", "This type alias takes no compile-time arguments.");
            }
            if (std::holds_alternative<TraitDecl>(node)) return traitApplication(file, ref, args);
            const auto* rec = std::get_if<TypeDecl>(&node);
            const auto* enumeration = std::get_if<EnumDecl>(&node);
            if (!rec && !enumeration) return deferred;
            const Site key{ref.file, ref.declaration.index};
            const auto& n = rec ? rec->name : enumeration->name;
            const auto& declared = rec ? rec->parameters : enumeration->parameters;
            if (!n || !declared) return deferred;
            const auto& params = *declared;
            collectParameters(key, params, typeParameters);
            if (!typeParameters.contains(key)) return deferred;
            auto shape = result.table[nominal(ref, *n)];
            const auto& generic = typeParameters.at(key);
            shape.parts.resize(params.items.size(), deferred);
            std::vector<bool> supplied(shape.parts.size());
            std::vector<ID> patterns(current ? shape.parts.size() : 0, deferred);
            if (auto issue = explicitArguments(file, args, params, generic, shape.parts, supplied, {}, {}, nullptr, &patterns)) return *issue;
            for (std::size_t i = 0; i < shape.parts.size(); ++i) {
                if (shape.parts[i] != deferred) continue;
                if (params.items[i].defaults.empty() && !params.items[i].pack)
                    return fail(args.at.source, "type.deduction-missing", "Supply the missing compile-time argument.");
                shape.parts[i] = defaultArgument(params, generic, shape.parts, i);
                if (shape.parts[i].index <= inferred.index) return shape.parts[i];
            }
            const auto id = internType(std::move(shape), args.at.source);
            if (current) {
                auto pattern = result.table[id];
                for (std::size_t i = 0; i < patterns.size(); ++i)
                    if (patterns[i] != deferred) pattern.parts[i] = patterns[i];
                local.applicationPatterns[patternSite(file, args.at.source.begin)] = result.table.intern(std::move(pattern));
            }
            instantiationSites.try_emplace(id, args.at.source);
            if (collectingImplementations) {
                pendingTypes.emplace_back(id, args.at.source);
                return id;
            }
            return permittedType(id, args.at.source) ? id : error;
        }
        inline bool activeAlias(Site site) const {
            return std::ranges::find(activeTypeAliases, site) != activeTypeAliases.end();
        }

        inline ID aliasCycle(Site site, SourceRange at) {
            const auto first = std::ranges::find(activeTypeAliases, site);
            cyclicTypeAliases.insert(first, activeTypeAliases.end());
            return fail(at, "type.declaration-cycle", "This type alias depends on itself.");
        }

        inline bool aliasDepth(SourceRange at) {
            if (activeTypeAliases.size() < maxInstantiationDepth && InstantiationLimits::stackAvailable()) return true;
            fail(depthDiagnostic(at));
            return false;
        }

        inline TypeAlias& typeAlias(DeclarationRef ref, const ComptimeParameterList& params) {
            const auto at = ast(ref.file).decls[ref.declaration.index].source;
            auto* scope = environment(at, ref.declaration).bindings;
            const Site site{ref.file, ref.declaration.index};
            auto [entry, fresh] = scope->aliases.try_emplace(site);
            if (fresh) {
                if (!InstantiationLimits::stackAvailable()) fail(depthDiagnostic(at));
                else {
                    activeTypeAliases.push_back(site);
                    entry->second.parameters = parameterPattern(site, params, &scope->bindings);
                    activeTypeAliases.pop_back();
                }
            }
            return entry->second;
        }

        inline ID aliasTarget(DeclarationRef ref, const AliasDecl& alias, TypeAlias& definition, const std::vector<ID>& arguments, SourceRange at) {
            const Site site{ref.file, ref.declaration.index};
            if (cyclicTypeAliases.contains(site)) return error;
            if (activeAlias(site)) return aliasCycle(site, at);
            if (const auto found = definition.targets.find(arguments); found != definition.targets.end()) return found->second;
            if (!aliasDepth(at)) return error;
            if (std::ranges::all_of(arguments, [&](ID argument) { return concreteType(argument); })) countInstance(at);
            activeTypeAliases.push_back(site);
            const auto source = ast(ref.file).decls[ref.declaration.index].source;
            const auto outer = environment(source);
            FunctionInstance evaluation{source, ref.declaration, {}, {}, {}};
            evaluation.callSite = at;
            if (outer.instance) {
                evaluation.owner = outer.instance->owner;
                evaluation.trait = outer.instance->trait;
                evaluation.defaultMethod = outer.instance->defaultMethod;
            }
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto name = alias.parameters->items[i].name->at.source;
                local.bindings.emplace(Site{name.file, name.begin}, arguments[i]);
            }
            const auto target = aliasOperand(ref.file, alias.target);
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            activeTypeAliases.pop_back();
            definition.targets.emplace(arguments, target);
            return target;
        }

        inline ID applyTypeAlias(FileID file, DeclarationRef ref, const AliasDecl& alias, const ComptimeArgumentList& args) {
            const auto& params = *alias.parameters;
            const Site site{ref.file, ref.declaration.index};
            // An active declaration is already expanding its target. Ordinary
            // nested arguments like ID<ID<u8>> run before that expansion starts.
            if (cyclicTypeAliases.contains(site)) return error;
            if (activeAlias(site)) return aliasCycle(site, args.at.source);
            auto& definition = typeAlias(ref, params);
            if (!definition.parameters) return error;
            const auto& generic = *definition.parameters;
            std::vector<ID> values(params.items.size(), deferred);
            std::vector<bool> supplied(values.size());
            std::vector<ID> patterns(current ? values.size() : 0, deferred);
            const auto source = ast(ref.file).decls[ref.declaration.index].source;
            const auto* enclosing = environment(source, ref.declaration).instance;
            const auto owner = enclosing ? enclosing->owner : std::nullopt;
            const auto trait = enclosing ? enclosing->trait : std::nullopt;
            if (auto issue = explicitArguments(file, args, params, generic, values, supplied, owner, trait, nullptr, &patterns)) return *issue;
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (values[i] != deferred) continue;
                if (params.items[i].defaults.empty() && !params.items[i].pack) return fail(args.at.source, "type.deduction-missing", "Supply the missing compile-time argument.");
                values[i] = defaultArgument(params, generic, values, i, owner, trait);
                if (values[i].index <= inferred.index) return values[i];
            }
            if (collectingImplementations) pendingRequirements.push_back({&params, values, args.at.source, deferred});
            else if (!requirements(params, values, args.at.source, owner, trait)) return error;
            const auto target = aliasTarget(ref, alias, definition, values, args.at.source);
            if (current && activeTypeAliases.empty() && target.index > inferred.index) {
                for (std::size_t i = 0; i < patterns.size(); ++i)
                    if (patterns[i] == deferred) patterns[i] = values[i];
                if (patterns != values) {
                    const auto pattern = aliasTarget(ref, alias, definition, generic.parameters, args.at.source);
                    local.applicationPatterns[patternSite(file, args.at.source.begin)] = substitute(generic, pattern, patterns);
                }
            }
            return target;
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
                    if (circularDup.emplace(file, expr.index).second) fail(node.source, "own.dup-cycle", "This condition depends on the `dup` mode it defines.");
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
        // A type may reuse the same argument many times. Cache the result
        // for each interned node instead of walking the expanded tree.
        mutable std::vector<std::optional<bool>> concreteTypes;
        inline bool concreteType(ID id) const {
            if (id.index >= concreteTypes.size()) concreteTypes.resize(result.table.entries.size());
            if (!concreteTypes[id.index].has_value()) concreteTypes[id.index] = isConcrete(id);
            return *concreteTypes[id.index];
        }

        inline bool isConcrete(ID id) const {
            const auto& shape = result.table[id];
            if (
                id.index <= inferred.index
                || shape.form == TypeForm::Parameter
                || shape.form == TypeForm::ValueParameter
                || shape.lengthParameter
                || shape.lengthExpression
                || genericDeclaration(id)
            ) return false;
            return std::ranges::all_of(shape.parts, [&](ID part) { return concreteType(part); })
                && std::ranges::all_of(shape.captures, [&](ID capture) { return concreteType(capture); });
        }
        inline bool hasTypeArgument(ID owner, ID argument) const {
            const auto& shape = result.table[owner];
            const auto contains = [&](ID part) { return part == argument || hasTypeArgument(part, argument); };
            return std::ranges::any_of(shape.parts, contains) || std::ranges::any_of(shape.captures, contains);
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
                // Do not expand a rejected payload again when computing enum layouts.
                rejectedTypes.insert(id);
                if (instantiationSites.contains(parent)) fail(instantiationSites.at(parent), "type.layout-cycle", "This instantiation has a recursive by-value field.");
                return mode;
            }
            evaluatingDup.insert(id);
            for (auto field : members->fields) {
                const auto at = fieldBinding(field).at.source;
                const auto concrete = specializeType(id, declarationType(field), at);
                result.fieldTypes[{id, field.file, field.declaration.index, field.declarator}] = concrete;
                if (concrete != error && permittedComponents(concrete, at)) child(concrete);
            }
            for (auto ref : members->blocks) {
                const auto* e = std::get_if<EnumDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                if (!e) continue;
                for (const auto& item : e->body.variants) {
                    const auto* v = std::get_if<Variant>(&item);
                    if (v && v->payload) {
                        const auto payload = specializeType(id, type(ref.file, *v->payload), v->at.source);
                        if (payload == error) continue;
                        child(payload);
                        if (duplication(payload) != DupMode::Implicit && result.table[enumTag(*members)].name == "void")
                            fail(v->at.source, "own.untagged-payload", "An untagged payload must have implicit `dup`.");
                    }
                }
                if (result.table[enumTag(*members)].name == "void") mode = DupMode::Implicit;
            }
            if (!members->duplications.empty()) {
                const auto ref = members->duplications.front();
                const auto& node = ast(ref.file).decls[ref.declaration.index];
                const auto& d = std::get<DupDecl>(node.syntax);
                const auto applies = d.condition ? dupCondition(ref.file, d.condition->expression, id) : std::optional{true};
                if (!applies) fail(node.source, "own.dup-condition", "The `dup` condition must evaluate to a compile-time boolean for this type.");
                if (d.mode && applies.value_or(false)) {
                    if (interner.text(*d.mode) == "void") disabled = true;
                    else if (disabled || !automatic) fail(instantiationSites.contains(id) ? instantiationSites.at(id) : node.source, "own.invalid-auto-dup", "Implicit `dup` requires implicit `dup` for every component and no destructor.");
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
                    if (alias->trait) answer = traitAlias(type(file, alias->target));
                    else if (aliasDepth(node.source)) {
                        const Site site{file, id.index};
                        activeTypeAliases.push_back(site);
                        answer = aliasOperand(file, alias->target);
                        activeTypeAliases.pop_back();
                    }
                    else answer = error;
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
                if (!fn->parameters.errors.empty()) answer = error;
                else if (!fn->comptimeParameters && !runtimePacks(fn->parameters))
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
                    const bool mut = writtenMutableType(file, vars->type);
                    answer = bindingType(valueTypeAt(type(file, vars->type), ast(file).types[vars->type.index].source), mut);
                    const auto value = result.table.valueType(answer);
                    if (value == inferred || result.table.inferredArray(value)) {
                        state.initialized.insert(key);
                        auto initial = constantExpression(file, item.initializer, {value, writtenPattern(file, vars->type, answer)});
                        const auto* assignment = std::get_if<AssignmentExpr>(&ast(file).exprs[ungroup(file, item.initializer).index].syntax);
                        if (assignment && interner.text(assignment->operation) == ":=" && result.table[initial].name == "void")
                            initial = fail(item.at.source, "own.transfer-value", "A transfer does not produce a value to bind.");
                        answer = bindingType(initial, mut);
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
                if (const auto* alias = std::get_if<AliasDecl>(&decl); alias && !alias->trait) {
                    const ComptimeArgumentList omitted{{entry->range, {}}, {}, {}};
                    if (alias->parameters) return appliedType(entry->range.file, entry, omitted);
                    const auto value = declarationType(*ref);
                    if (result.table[value].form == TypeForm::AliasDeclaration)
                        return appliedType(entry->range.file, entry, omitted);
                    rememberAlias(*entry, value);
                    return value;
                }
                return declarationType(*ref);
            }
            if (target.status == NameStatus::Local && target.binding) {
                const auto& bindings = lexicalBindings(*entry);
                if (target.kind == "pack") {
                    const auto value = packBinding(entry);
                    if (result.table[value].form == TypeForm::Pack || packParameters.contains(value)) {
                        if (readingPackPattern) return value;
                        return fail(entry->range, "type.bare-pack", "A pack must be expanded, indexed, iterated or queried.");
                    }
                    if (const auto known = valueBinding(entry); known != deferred)
                        return asType ? fail(entry->range, "type.name-category", "This pack contains values.") : result.table[known].parts.front();
                    return value;
                }
                if (auto it = bindings.find({target.binding->file, target.binding->begin}); it != bindings.end()) {
                    if (const auto value = valueBinding(entry); value != deferred)
                        return asType ? fail(entry->range, "type.name-category", "A compile-time value is not a type.") : result.table[value].parts.front();
                    if ((target.kind == "comptime-parameter") != asType) return fail(entry->range, "type.name-category", "The name has the wrong category here.");
                    return specializeBinding(it->second, entry->range);
                }
            }
            if (target.status == NameStatus::None) {
                const auto& shape = result.table[expected];
                if (shape.declaration) {
                    const auto it = index.members.find(*shape.declaration);
                    if (it != index.members.end() && !it->second.complete) return deferred;
                }
                if (entry->name) {
                    const auto& module = index.graph.modules[index.graph.files.at(entry->range.file).module.index];
                    const auto symbol = *entry->name;
                    if (module.conflictingNames.contains(symbol)) return error;
                    if (const auto shared = module.nameSites.find(symbol); shared != module.nameSites.end())
                        return fail(entry->range, "type.unknown-name", "No binding for " + diagnosticCode(word) + " in this file.",
                            "Write " + diagnosticCode("module:" + std::string(word)) + " or import the declaration.", {{shared->second, "Declaration in this module"}});
                    if (const auto hidden = module.privateSites.find(symbol); hidden != module.privateSites.end()) {
                        std::vector<DiagnosticRelated> declarations;
                        for (auto at : hidden->second) declarations.push_back({at, "Private declaration"});
                        return fail(entry->range, "type.unknown-name", diagnosticCode(word) + " is private to each file that declares it.", {}, std::move(declarations));
                    }
                }
                return fail(entry->range, "type.unknown-name", "No binding for " + diagnosticCode(word) + " in this context.");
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
                result.diagnostics.push_back({"type.redundant-void-mutability", "The `!` on `void` has no effect.", at, {}, DiagnosticSeverity::Warning});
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
            const auto* expr = std::get_if<ExprID>(&base);
            const auto* name = expr ? use(file, *expr) : nullptr;
            const auto subject = name && name->target.binding && !namesType(file, *expr)
                ? expression(file, *expr)
                : typeArgument(file, base);
            return result.table.valueType(runtimeType(subject));
        }

        inline std::optional<ID> reflectedElement(FileID file, TypeOrExpr base, const PathSegment& segment) {
            if (!segment.name || interner.text(segment.name->symbol) != "ElementType") return {};
            const auto subject = reflectionBase(file, base);
            if (!subject) return {};
            const auto owner = reflectionType(file, *subject);
            if (!concreteType(owner)) return deferred;
            const auto& t = result.table[owner];
            if (t.form == TypeForm::Array) return t.parts.front();
            return fail(segment.name->at.source, "type.array-reflection", "`ElementType` requires an array type.");
        }

        inline ID bareTypeDeclaration(FileID file, TypeOrExpr operand) {
            const NameUse* name = nullptr;
            if (const auto* type = std::get_if<TypeID>(&operand)) {
                const auto& syntax = ast(file).types[type->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) return bareTypeDeclaration(file, group->type);
                if (const auto* named = std::get_if<NamedType>(&syntax); named && !named->arguments) name = use(file, *type);
                if (const auto* path = std::get_if<PathType>(&syntax); path && !path->segment.arguments) name = use(file, *type);
            }
            else {
                const auto expr = ungroup(file, std::get<ExprID>(operand));
                const auto& syntax = ast(file).exprs[expr.index].syntax;
                if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) return bareTypeDeclaration(file, wrapped->type);
                if (!typeArguments(file, expr)) name = use(file, expr);
            }
            if (const auto* ref = identity(name)) {
                const auto& syntax = syntaxOf(*ref);
                if (const auto* record = std::get_if<TypeDecl>(&syntax); record && record->parameters && record->name)
                    return nominal(*ref, *record->name);
                if (const auto* enumeration = std::get_if<EnumDecl>(&syntax); enumeration && enumeration->parameters && enumeration->name)
                    return nominal(*ref, *enumeration->name);
                if (const auto* alias = std::get_if<AliasDecl>(&syntax); alias && !alias->trait && alias->name) {
                    if (!alias->parameters) return declarationType(*ref);
                    const Site site{ref->file, ref->declaration.index};
                    if (cyclicTypeAliases.contains(site)) return error;
                    if (activeAlias(site)) return aliasCycle(site, name->range);
                    // This value denotes the declaration for comparison and
                    // forwarding. An application still produces its target.
                    return result.table.intern({TypeForm::AliasDeclaration, std::string(interner.text(alias->name->symbol)), {}, {}, site});
                }
            }
            return deferred;
        }

        inline ID aliasOperand(FileID file, TypeOrExpr operand) {
            const auto declaration = bareTypeDeclaration(file, operand);
            return declaration == deferred ? typeArgument(file, operand) : declaration;
        }

        inline ID typeArgument(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) return type(file, *id);
            const auto id = std::get<ExprID>(operand);
            const auto& node = ast(file).exprs[id.index];
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&node.syntax)) return type(file, wrapped->type);
            if (const auto* group = std::get_if<GroupExpr>(&node.syntax)) return typeArgument(file, group->expression);
            if (const auto* folded = std::get_if<FoldExpr>(&node.syntax)) return combinationFold(file, id, *folded);
            if (const auto* literal = std::get_if<LiteralExpr>(&node.syntax); literal && interner.text(literal->spelling) == "void") {
                result.files.at(file).typeLiterals.insert(id.index);
                return result.table.primitive("void");
            }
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
            if (const auto* array = std::get_if<IndexExpr>(&node.syntax); array && !array->slice) {
                const auto* name = operandName(file, array->operand);
                const auto pack = packBinding(name);
                if (packParameters.contains(pack)) return packElementPattern(file, pack, array->index);
                if (result.table[pack].form == TypeForm::Pack) {
                    if (const auto index = packIndex(file, *array, pack)) return result.table[pack].parts[*index];
                    return error;
                }
                return arrayType(file, typeArgument(file, array->operand), array->index);
            }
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
                    const auto parameter = transfer ? prefix->operand : value;
                    const bool mut = callableMutableType(file, parameter);
                    if (transfer && mut)
                        return fail(arg.at.source, "type.callable-transfer-mutability", "A transfer parameter type cannot have a top-level !.");
                    shape.transfers.push_back(transfer);
                    shape.parts.push_back(bindingType(typeArgument(file, parameter), mut));
                }
                return callableType(std::move(shape));
            }
            return fail(node.source, "type.argument-type", "This compile-time argument must be a type.");
        }

        inline ID type(FileID file, TypeID id) {
            const Site key{file, id.index};
            if (readingPackPattern || activeExpansion(ast(file).types[id.index].source)) return readType(file, id);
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
            if (const auto* folded = std::get_if<TraitFoldType>(&syntax)) {
                const auto before = result.diagnostics.size();
                const auto frames = expand(node.source);
                if (!frames) return result.diagnostics.size() == before ? deferred : error;
                if (frames->empty()) return fail(current && current->callSite ? *current->callSite : node.source,
                    "type.pack-fold", "A fold requires at least one pack element.");
                ID combined = deferred;
                for (const auto& frame : *frames) {
                    const auto element = inExpansion(frame, [&] { return type(file, folded->operand); });
                    combined = combined == deferred ? element : combination(interner.text(folded->operation), combined, element);
                }
                return combined;
            }
            if (const auto* combined = std::get_if<TraitCombinationType>(&syntax))
                return combination(interner.text(combined->operation), type(file, combined->left), type(file, combined->right));
            if (const auto* qual = std::get_if<QualifierType>(&syntax)) {
                const auto op = interner.text(qual->qualifier);
                if (op != "!" && op != "?" && op != "*") return deferred;
                const auto operand = typeArgument(file, qual->type);
                const auto base = result.table.valueType(operand);
                if (op == "*" && result.table[base].form == TypeForm::TraitCombination)
                    return fail(node.source, "type.trait-pointer", "A trait pointer must identify one concrete trait.");
                if (result.table[operand].name == "^")
                    return fail(node.source, "type.noreturn-attribute", "`^` only appears as a direct return type.");
                if (
                    op == "?"
                    && operand != error
                    && concreteType(operand)
                    && result.table[operand].form != TypeForm::Pointer
                    && (result.table[operand].form != TypeForm::Closure || !result.table[operand].captures.empty())
                )
                    return fail(node.source, "type.nullable-type", "Only a pointer or a closure without captures can be nullable.");
                return result.table.wrap(op == "!" ? TypeForm::Mutable : op == "?" ? TypeForm::Nullable : TypeForm::Pointer, operand);
            }
            if (const auto* range = std::get_if<RangeType>(&syntax)) {
                return rangeType(node.source, type(file, range->first), type(file, range->last), range->inclusive);
            }
            if (const auto* slice = std::get_if<SliceType>(&syntax)) return result.table.wrap(TypeForm::Slice, typeArgument(file, slice->element));
            if (const auto* array = std::get_if<ArrayType>(&syntax)) {
                if (array->length) {
                    const auto pack = packBinding(operandName(file, array->element));
                    if (packParameters.contains(pack)) return packElementPattern(file, pack, *array->length);
                    if (result.table[pack].form == TypeForm::Pack) {
                        if (const auto index = packIndex(file, IndexExpr{{}, *array->length, false}, pack)) return result.table[pack].parts[*index];
                        return error;
                    }
                }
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
            if (const auto* fn = std::get_if<FunctionType>(&syntax)) return signature(file, fn->result, fn->parameters, TypeForm::Function, deferred, true);
            if (const auto* fn = std::get_if<ClosureType>(&syntax)) {
                const auto sig = signature(file, fn->result, fn->parameters, TypeForm::Closure, deferred, true);
                if (sig.index <= inferred.index || fn->captures.empty()) return sig;
                auto shape = result.table[sig];
                for (auto c : fn->captures) {
                    const auto capture = valueTypeAt(type(file, c), ast(file).types[c.index].source);
                    if (capture.index <= inferred.index) return capture;
                    shape.captures.push_back(bindingType(capture, writtenMutableType(file, c)));
                }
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
            checkEvaluation(at);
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

        inline ID arrayType(FileID file, ID element, ExprID bound, bool symbolic = false) {
            if (element == deferred || element == error) return element;
            const auto at = ast(file).exprs[bound.index].source;
            const auto* direct = use(file, ungroup(file, bound));
            auto parameter = valueBinding(direct);
            if (symbolic && direct && direct->target.binding) {
                const auto where = *direct->target.binding;
                if (const auto found = global.bindings.find({where.file, where.begin}); found != global.bindings.end())
                    parameter = found->second;
            }
            if (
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
                const auto& bindings = symbolic ? global.bindings : lexicalBindings(name);
                const auto param = bindings.find({file, where.begin});
                if (param == bindings.end()) continue;
                const auto argument = symbolic ? param->second : specializeBinding(param->second, name.range);
                expression.bindings.emplace(where.begin, argument);
                dependent |= !concreteType(argument);
            }
            if (dependent) {
                SemanticType array{TypeForm::Array, {}, {element}};
                array.lengthExpression = std::move(expression);
                return result.table.intern(std::move(array));
            }
            if (symbolic) return deferred;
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

        inline ID finishExpression(FileID file, ExprID id, ID actual, ID expected, bool exact, ExpressionUse use) {
            const auto& shape = result.table[actual];
            if (use == ExpressionUse::Index && (shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange)) {
                if (!result.table.accepts(expected, shape.parts.front(), false))
                    actual = fail(ast(file).exprs[id.index].source, "type.slice-bounds", "The range bounds must be implicitly convertible to `usize`.");
                expected = deferred;
            }
            return finish(file, id, actual, expected, exact);
        }

        inline ID expression(FileID file, ExprID id, Expected context = fixedType(deferred), bool exact = false, ExpressionUse use = ExpressionUse::Value) {
            const auto& node = ast(file).exprs[id.index];
            const auto at = node.source;
            const auto expected = result.table.valueType(context.type);
            // An operator nested in a contextual operand gets its type from its
            // own operands. Reuse its records while checking the outer operand
            // against each parameter. A trial owns its copy of these records.
            std::optional<OperatorOperandKey> key;
            if (operatorOperandRange && !evaluatingDefault && expected != error && at.file == operatorOperandRange->file
                && at.begin >= operatorOperandRange->begin && at.end <= operatorOperandRange->end) {
                const auto* call = std::get_if<CallExpr>(&node.syntax);
                const auto* path = call ? std::get_if<PathExpr>(&ast(file).exprs[ungroup(file, call->callee).index].syntax) : nullptr;
                if ((std::holds_alternative<BinaryExpr>(node.syntax) && !literals(file).matches(id))
                    || std::holds_alternative<ComparisonExpr>(node.syntax)
                    || (path && path->segment.operation && path->segment.operation->spelling)) {
                    key.emplace(file, id.index, currentID, expansionContext().path, use, wrapping, needConstant, shortCircuited, reachable);
                    auto found = checkedOperandOperators.find(*key);
                    if (found != checkedOperandOperators.end() && record(file, id).type == found->second)
                        return finishExpression(file, id, found->second, expected, exact, use);
                }
            }
            const auto firstDiagnostic = result.diagnostics.size();
            const auto firstExit = operandExits.size();
            auto& checked = record(file, id);
            checked.selectedBranch.reset();
            if (current) local.expressionPatterns.erase(patternSite(file, id.index));
            checked.constantValue.reset();
            checked.constantBits.reset();
            checked.unevaluatedConstant = false;
            const auto pattern = result.table.valueType(context.pattern);
            auto actual = expected == error || index.files.at(file)->hasError(at) ? error
                : infer(file, id, {expected, pattern, context.operandProbe, context.allowUntyped}, use);
            if (actual != error && childDiverges(file, node.syntax)) actual = result.table.primitive("^");
            const auto finished = finishExpression(file, id, actual, expected, exact, use);
            if (key && finished.index > inferred.index && finished == actual
                && std::ranges::all_of(operandExits | std::views::drop(firstExit), [&](const auto& target) {
                    return target && target->file == at.file && target->begin >= at.begin && target->end <= at.end;
                })
                && std::ranges::none_of(result.diagnostics | std::views::drop(firstDiagnostic),
                    [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; }))
                checkedOperandOperators.insert_or_assign(std::move(*key), actual);
            return finished;
        }

        inline ID finish(FileID file, ExprID id, ID actual, ID expected, bool exact) {
            const auto at = ast(file).exprs[id.index].source;
            expected = result.table.valueType(expected);
            actual = result.table.valueType(actual);
            const bool dependentArray = checkingDefinitions && expected != actual && matchDependentArrays(expected, actual);
            if (result.table[actual].name != "^" && !result.table.accepts(expected, actual, exact) && !dependentArray)
                actual = mismatch(at, expected, actual);
            auto& checked = record(file, id);
            checked.type = actual;
            checked.expected = expected;
            checked.category = actual == deferred || actual == error ? ValueCategory::Unknown : category(file, id);
            if (
                evaluatingDefault
                && !evaluatingDefault->address
                && (checked.stringSliceLength || (checked.constantValue && result.table[*checked.constantValue].address))
            ) {
                if (evaluatingDefault->contains(at)) evaluatingDefault->address = at;
            }
            checked.conversions = dependentArray ? std::vector<ImplicitConversion>{} : implicitConversions(actual, expected);
            if (actual == error) {
                checked.constantValue.reset();
                checked.constantBits.reset();
                checked.unevaluatedConstant = false;
                checked.stringSliceLength.reset();
            }
            return actual;
        }

        // A symbolic length can be written by a different expression at the
        // source and destination. Any valid instance has equal lengths: array
        // values cannot convert. Keep the element type for the ownership check.
        inline bool matchDependentArrays(ID expected, ID actual) const {
            if (expected == actual) return true;
            const auto& to = result.table[expected];
            const auto& from = result.table[actual];
            return to.form == TypeForm::Array && from.form == TypeForm::Array
                && (to.length == from.length || to.lengthParameter || to.lengthExpression || from.lengthParameter || from.lengthExpression)
                && matchDependentArrays(to.parts.front(), from.parts.front());
        }

        inline std::vector<ImplicitConversion> implicitConversions(ID actual, ID expected) const {
            std::vector<ImplicitConversion> conversions;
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
                if (base != actual) conversions.push_back({to.form == TypeForm::Primitive ? "widen" : "removeMutability", base});
                if (nullable) conversions.push_back({"nullable", expected});
            }
            return conversions;
        }

        // A dependent path can start with either a type expression or a
        // value. Its base supplies a static type only, never a bound receiver.
        inline ID pathOwner(FileID file, ExprID id, const PathExpr& path) {
            auto& owner = record(file, id).pathOwner;
            if (owner) return *owner;
            const auto* base = std::get_if<ExprID>(&path.base);
            if (writtenTraitCombination(file, path.base)) owner = traitOperand(file, path.base);
            else if (base && !namesType(file, *base)) {
                const auto previous = std::exchange(pathBase, ast(file).exprs[base->index].source);
                const auto& syntax = ast(file).exprs[ungroup(file, *base).index].syntax;
                const auto use = std::holds_alternative<TraitQueryExpr>(syntax) ? ExpressionUse::Projection : ExpressionUse::Value;
                owner = result.table.withoutOuterAttributes(expression(file, *base, fixedType(deferred), false, use));
                pathBase = previous;
            }
            else {
                const auto* args = pathBaseArguments(file, path.base);
                const auto* trait = args ? pathTraitDeclaration(file, path) : nullptr;
                owner = trait ? traitApplication(file, *trait, *args, true) : typeArgument(file, path.base);
            }
            return *owner;
        }

        inline const DeclarationRef* pathTraitDeclaration(FileID file, const PathExpr& path) {
            const auto* ref = identity(operandName(file, path.base));
            if (!ref) return nullptr;
            const auto& syntax = syntaxOf(*ref);
            const auto* alias = std::get_if<AliasDecl>(&syntax);
            return std::holds_alternative<TraitDecl>(syntax) || (alias && alias->trait) ? ref : nullptr;
        }

        inline bool isTraitPath(FileID file, const PathExpr& path, ID owner) {
            const auto form = result.table[owner].form;
            return form == TypeForm::Trait || form == TypeForm::TraitCombination || traitKindParameters.contains(owner)
                || pathTraitDeclaration(file, path);
        }

        inline ID missingPathTraitArguments(SourceRange at) {
            return fail(at, "type.trait-path", "Write the compile-time arguments of the trait before the member, as in `Trait<u32>:method(value)`.");
        }

        inline ID pathTrait(FileID file, const PathExpr& path, ID trait, SourceRange at) {
            if (const auto* ref = pathTraitDeclaration(file, path); ref && !pathBaseArguments(file, path.base)) {
                const auto& syntax = syntaxOf(*ref);
                const auto* declared = std::get_if<TraitDecl>(&syntax);
                if (declared ? declared->parameters.has_value() : std::get<AliasDecl>(syntax).parameters.has_value())
                    return missingPathTraitArguments(at);
            }
            if (trait.index <= inferred.index) return trait;
            if (traitKindParameters.contains(trait)) return deferred;
            if (result.table[trait].form != TypeForm::Trait)
                return fail(at, "type.trait-path", "Use a single concrete trait, as in `Trait:method(value)`.");
            return trait;
        }

        inline ID uncalledTraitPath(SourceRange at) {
            return fail(at, "type.trait-path", "Call the method with its receiver, as in `Trait:method(value)`, or write `(Trait in Type):method` for a function value.");
        }

        inline ID dependentMember(FileID file, ExprID id, const PathExpr& path) {
            const auto& name = *path.segment.name;
            const auto at = name.at.source;
            const auto owner = pathOwner(file, id, path);
            auto& checked = record(file, id);
            if (isTraitPath(file, path, owner)) {
                const auto trait = pathTrait(file, path, owner, at);
                if (trait.index <= inferred.index) return trait;
                if (traitMember(checked, name, deferred, trait, false) == error) return error;
                return uncalledTraitPath(at);
            }
            if (owner == error || owner == deferred) return owner;
            const auto& shape = result.table[owner];
            if (shape.form == TypeForm::TraitImplementation)
                return traitMember(checked, name, shape.parts[0], shape.parts[1], false);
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
                    if (fn.comptimeParameters || runtimePacks(fn.parameters)) return deferred;
                    if (path.segment.arguments) return fail(at, "type.argument-count", "This function has no compile-time parameters.");
                    if (shape.parts.empty()) return declarationType(ref);
                    return instantiateMethod(file, id, at, ref, fn, owner);
                }
                if (!members->completeBody) return deferred;
            }
            if (shape.form != TypeForm::TraitSelf && !concreteType(owner)) return deferred;
            return fail(at, "resolve.type-member", "The type has no member named " + diagnosticCode(interner.text(name.symbol)) + ".");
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
                    if (!genericDeclaration(explicitType)) owner = explicitType;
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
                        if (context.operandProbe) {
                            operandNeedsContext = true;
                            return deferred;
                        }
                        if (!requireArguments) return deferred;
                        const auto& param = enumeration.parameters->items[i];
                        if (param.defaults.empty()) return fail(entry->range, "type.deduction-missing", "Supply a compile-time argument for " + diagnosticCode(interner.text(param.name->symbol)) + ".");
                        values[i] = defaultArgument(*enumeration.parameters, params, values, i);
                        if (values[i].index <= inferred.index) return values[i];
                    }
                    auto s = result.table[nominal(*ref, *enumeration.name)];
                    s.parts = std::move(values);
                    owner = internType(std::move(s), entry->range);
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
            if (current && pattern != owner) local.expressionPatterns[patternSite(file, id.index)] = pattern;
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

        inline LiteralEvaluator literals(FileID file) {
            auto* expansion = current && current == expansionOwner && current->source.file == file && !expansionPath.empty()
                ? &current->expansions[expansionPath] : nullptr;
            return {ast(file), interner, result, current, literalSubtrees.at(file), expansion, shortCircuited};
        }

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
            const auto* referenced = identity(use(ref.file, target));
            if (!referenced) return false;
            auto declaration = *referenced;
            const auto* alias = std::get_if<AliasDecl>(&syntaxOf(declaration));
            if (alias && alias->trait) return false;
            if (alias && !alias->parameters) {
                const auto owner = declarationType(declaration);
                if (!genericDeclaration(owner)) return false;
                declaration = declarationOf(owner);
                alias = std::get_if<AliasDecl>(&syntaxOf(declaration));
            }
            const Site site{declaration.file, declaration.declaration.index};
            const auto pattern = typeParameters.find(site);
            if (pattern == typeParameters.end() && !alias) return false;
            const auto& syntax = ast(ref.file).types[target.index].syntax;
            const auto* named = std::get_if<NamedType>(&syntax);
            const auto* path = std::get_if<PathType>(&syntax);
            const auto* args = named && named->arguments ? &*named->arguments : path && path->segment.arguments ? &*path->segment.arguments : nullptr;
            if (!args || !std::ranges::all_of(args->items, [](const auto& arg) { return std::holds_alternative<ComptimeParameter>(arg); }))
                return false;
            if (alias && alias->parameters) {
                auto& definition = typeAlias(declaration, *alias->parameters);
                if (!definition.parameters) return true;
                auto expanded = *definition.parameters;
                expanded.signature = aliasTarget(declaration, *alias, definition, expanded.parameters, args->at.source);
                if (expanded.signature.index <= inferred.index) return true;
                const auto& targetType = result.table[expanded.signature];
                if (targetType.form != TypeForm::Nominal || targetType.parts.empty() || !targetType.declaration) {
                    fail(args->at.source, "type.trait-target", "A generic implementation must target a parametric type.");
                    return true;
                }
                if (!bindImplementationParameters(ref, *args, expanded)) return true;
                aliasedImplementations[*targetType.declaration].emplace_back(ref, std::move(expanded), &*alias->parameters);
                implementationBodies[*targetType.declaration].push_back(std::get<TraitImplementationDecl>(syntaxOf(ref)).body.at.source);
                return true;
            }
            else {
                if (pattern == typeParameters.end() || !bindImplementationParameters(ref, *args, pattern->second)) return true;
                genericImplementations[site].push_back(ref);
            }
            implementationBodies[site].push_back(std::get<TraitImplementationDecl>(syntaxOf(ref)).body.at.source);
            return true;
        }

        inline bool bindImplementationParameters(DeclarationRef ref, const ComptimeArgumentList& args, const GenericFunction& pattern) {
            if (args.items.size() != pattern.parameters.size()) {
                fail(args.at.source, "type.argument-count", "Declare one compile-time parameter for each parameter of the type.");
                return false;
            }
            for (std::size_t i = 0; i < args.items.size(); ++i) {
                const auto& param = std::get<ComptimeParameter>(args.items[i]);
                if (param.name) global.bindings.emplace(Site{ref.file, param.name->at.source.begin}, pattern.parameters[i]);
            }
            return true;
        }

        inline bool implementationEnabled(DeclarationRef ref, ID owner) {
            const auto& impl = std::get<TraitImplementationDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
            if (!impl.condition) return true;
            const auto answer = evaluateCondition(ref, impl.condition->expression, result.table.valueType(owner), {}, {});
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
                if (!added) result.diagnostics.push_back({"type.duplicate-member", "This member has already been declared.", name->at.source, {{it->second, "Previous binding"}}});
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

        inline ID traitApplication(FileID file, DeclarationRef ref, const ComptimeArgumentList& args, bool path = false) {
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
                if (values[i] == deferred && (params->items[i].pack || !params->items[i].defaults.empty())) values[i] = defaultArgument(*params, pattern->second, values, i);
                if (values[i] == deferred) return path ? missingPathTraitArguments(args.at.source)
                    : fail(args.at.source, "type.deduction-missing", "A trait argument is missing.");
            }
            const auto id = trait && trait->name ?
                result.table.intern({TypeForm::Trait, std::string(interner.text(trait->name->symbol)), values, {}, site})
                : deferred;
            if (collectingImplementations) pendingRequirements.push_back({&*params, values, args.at.source, id});
            else if (!requirements(*params, values, args.at.source)) return error;
            if (alias) {
                if (std::ranges::any_of(params->items, &ComptimeParameter::pack)) {
                    auto& definition = typeAlias(ref, *params);
                    return traitAlias(aliasTarget(ref, *alias, definition, values, args.at.source));
                }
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
            owner = result.table.valueType(owner);
            constraint = result.table.valueType(constraint);
            const auto& shape = result.table[constraint];
            if (shape.form == TypeForm::TraitCombination) {
                const auto a = satisfies(owner, shape.parts[0]);
                if (shape.parts.size() == 1) return a;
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
                return fail(at, "type.deduction-missing", "Supply a compile-time argument for " + diagnosticCode(name) + ".");
            if (conditionErrors.emplace(at.file, at.begin, param.at.source.file, param.at.source.begin).second)
                fail(at, "type.constraint", diagnosticCode(result.table.spelling(failure.argument)) + " does not meet the requirement of " + diagnosticCode(name) + ".");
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
                const auto argument = runtimeType(args[offset + i]);
                const auto& group = result.table[argument];
                const auto elements = group.form == TypeForm::Pack ? group.parts : std::vector<ID>{argument};
                for (const auto arg : elements) {
                    const auto& param = params.items[i];
                    // Only the implementation can answer constraints about self.
                    // Member lookup inside the body still sees the declaring trait.
                    if (!concreteType(arg) || result.table[arg].form == TypeForm::TraitSelf || !param.name) continue;
                    const auto kind = result.table[arg].form;
                    const bool trait = kind == TypeForm::Trait || kind == TypeForm::TraitCombination;
                    if (param.category) {
                        const auto name = interner.text(*param.category);
                        const auto* members = membersOf(result.table.valueType(arg));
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
            owner = result.table.valueType(owner);
            // Queries inspect the implementing type, but the receiver and the
            // method signature keep the abstract self type of the default body.
            if (!validatingDefault() || result.table[owner].form != TypeForm::TraitSelf)
                info.constantBits = satisfies(runtimeType(owner), runtimeType(constraint));
            if (result.table[constraint].form != TypeForm::Trait) return result.table.primitive("bool");
            return result.table.intern({TypeForm::TraitImplementation, "trait implementation", {owner, constraint}, {}, result.table[constraint].declaration});
        }

        inline void indexOutOfLineImplementation(DeclarationRef ref, TypeID target) {
            const auto& nodes = ast(ref.file).types;
            const auto* syntax = &nodes[target.index].syntax;
            while (const auto* group = std::get_if<GroupType>(syntax)) syntax = &nodes[group->type.index].syntax;
            const auto* qualifier = std::get_if<QualifierType>(syntax);
            const auto writtenMutable = qualifier && interner.text(qualifier->qualifier) == "!";
            if (!writtenMutable && collectGenericImplementation(ref, target)) return;
            const auto owner = writtenMutable ? deferred : type(ref.file, target);
            if (writtenMutable || owner != result.table.valueType(owner)) {
                fail(
                    nodes[target.index].source,
                    "type.trait-mutable-target",
                    "A trait implementation target must be written without an outermost `!`.",
                    "Use the type without the outermost `!`."
                );
                return;
            }
            indexImplementation(ref, owner);
        }

        inline void indexImplementation(DeclarationRef ref, ID owner, bool specialized = false, const GenericFunction* pattern = nullptr, const std::vector<ID>& arguments = {}) {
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
            if (pattern) identity = substitute(*pattern, identity, arguments);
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
            if (!specialized) checkImplementationInterface(segment, owner, identity);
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
                if (trait != error && trait != deferred) fail(at, "type.trait-forward", "An enum can forward only concrete traits joined with `&`.");
                return;
            }
            auto& entry = implementations[owner].emplace_back(ImplementedTrait{declarationOf(trait), trait, {}, at});
            entry.forwarded = true;
            entry.operators = traits.at(*shape.declaration).operators;
        }

        inline const std::vector<ImplementedTrait>* implementationsFor(ID owner) {
            owner = result.table.valueType(owner);
            const auto* members = membersOf(owner);
            if (members && concreteType(owner) && indexedSpecializations.insert(owner).second) {
                if (!result.table[owner].parts.empty()) {
                    for (auto impl : members->implementations) indexImplementation(impl, owner, true);
                    const auto site = *result.table[owner].declaration;
                    if (auto found = genericImplementations.find(site); found != genericImplementations.end())
                        for (auto impl : found->second) indexImplementation(impl, owner, true);
                    if (auto found = aliasedImplementations.find(site); found != aliasedImplementations.end())
                        for (const auto& impl : found->second) {
                            const auto& pattern = impl.pattern;
                            std::vector<ID> arguments(pattern.parameters.size(), deferred);
                            const std::vector<bool> fixed(arguments.size());
                            if (pattern.match(result.table, pattern.signature, owner, arguments, fixed) != GenericFunction::Match::Success
                                || std::ranges::any_of(arguments, [&](ID value) { return !concreteType(value); })) continue;
                            ArgumentFailure ignored;
                            const auto at = ast(impl.implementation.file).decls[impl.implementation.declaration.index].source;
                            if (!requirements(*impl.parameters, arguments, at, {}, {}, &ignored)) continue;
                            for (std::size_t i = 0; i < arguments.size(); ++i)
                                implementationArguments[owner].emplace(pattern.parameters[i], arguments[i]);
                            indexImplementation(impl.implementation, owner, true, &pattern, arguments);
                        }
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
            auto sig = traitSignature(method, traitSelf(trait), trait, arguments);
            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(method)); fn && runtimePacks(fn->parameters)) {
                if (current->signature.index <= inferred.index) return;
                auto shape = result.table[current->signature];
                if (!fn->parameters.items.empty() && fn->parameters.items.front().receiver)
                    shape.parts[1] = bindingType(traitSelf(trait), fn->parameters.items.front().mutableReceiver);
                sig = result.table.intern(std::move(shape));
            }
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
                for (auto& part : stmt.itemConversions) part.target = runtimeType(part.target);
            }
            for (auto& [id, expr] : instance.expressions) {
                expr.type = runtimeType(expr.type);
                expr.expected = runtimeType(expr.expected);
                if (expr.layoutType) expr.layoutType = runtimeType(*expr.layoutType);
                if (expr.unwrapBindingPayload) expr.unwrapBindingPayload = runtimeType(*expr.unwrapBindingPayload);
                if (expr.traitOwner) expr.traitOwner = runtimeType(*expr.traitOwner);
                if (expr.trait) expr.trait = runtimeType(*expr.trait);
                if (expr.pathOwner) expr.pathOwner = runtimeType(*expr.pathOwner);
                if (expr.constantValue) expr.constantValue = runtimeType(*expr.constantValue);
                for (auto& part : expr.conversions) part.target = runtimeType(part.target);
                for (auto& [offset, shorthand] : expr.shorthands) {
                    shorthand.type = runtimeType(shorthand.type);
                    for (auto& part : shorthand.conversions) part.target = runtimeType(part.target);
                }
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
                bindOperator(expr.iterationOperator, expr.iterationInstance);
            }
        }

        inline std::optional<TraitTarget> traitMethod(
            ID owner,
            const ImplementedTrait& impl,
            DeclarationRef requirement,
            SourceRange at,
            const std::vector<ID>& args = {},
            ID concreteSignature = deferred,
            const std::vector<std::size_t>& parameterSlots = {}
        ) {
            owner = result.table.valueType(owner);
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
                const auto found = implementingOperator(requirement, owner, impl);
                if (found) ref = *found;
                else if (!operatorDecl(requirement).body) return {};
            }
            const auto& params = methodParameters(ref);
            if ((params ? params->items.size() : 0) != args.size()) return {};
            const auto sig = concreteSignature != deferred ? concreteSignature : traitSignature(ref, owner, impl.identity, args);
            if (sig.index <= inferred.index) return {};
            std::vector<ID> key{owner, impl.identity};
            key.insert(key.end(), args.begin(), args.end());
            auto id = functionInstance(at, ref, key, sig, owner, parameterSlots);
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
                        if (const auto* implementation = this->implementation(payload, impl.identity)) {
                            const auto signature = fn && concreteSignature != deferred && runtimePacks(fn->parameters)
                                ? dispatchSignature(concreteSignature, payload, fn->parameters.items.front().mutableReceiver) : deferred;
                            target = traitMethod(payload, *implementation, requirement, at, args, signature, parameterSlots);
                        }
                    }
                }
            }
            return TraitTarget{ref, *id};
        }

        inline std::optional<DeclarationRef> implementingOperator(DeclarationRef requirement, ID owner, const ImplementedTrait& impl) {
            const auto& op = operatorDecl(requirement);
            const auto name = op.operation.spelling ? interner.text(*op.operation.spelling) : std::string_view{};
            const auto receiver = !op.parameters.items.empty() && op.parameters.items.front().receiver ? 0u : 1u;
            const auto conversion = op.operation.conversion ? conversionTarget(requirement, owner, impl.identity) : deferred;
            return findOperator(impl.operators, name, op.parameters.items.size(), receiver, conversion, owner, impl.identity);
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
            if (const auto* expected = std::get_if<FunctionDecl>(&syntaxOf(requirement))) {
                const auto& actual = std::get<FunctionDecl>(syntaxOf(definition));
                if (!std::ranges::equal(expected->parameters.items, actual.parameters.items, {}, &Parameter::pack, &Parameter::pack)) return false;
            }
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
            if (owner != result.table.valueType(owner)) return;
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
                    fail(at, "type.duplicate-implementation", "This type already implements " + diagnosticCode(result.table.spelling(impl.identity)) + ".");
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
                        "Expected the field " + diagnosticCode(interner.text(name)) + " with exact type " + diagnosticCode(result.table.spelling(wanted)) + "."
                    );
                }
                if (impl.forwarded) {
                    for (auto ref : concrete->blocks) for (const auto& item : std::get<EnumDecl>(syntaxOf(ref)).body.variants) {
                        const auto* v = std::get_if<Variant>(&item);
                        if (!v || !v->name) continue;
                        if (v->payload) {
                            const auto payload = specializeType(owner, type(ref.file, *v->payload));
                            if (!satisfies(payload, impl.identity))
                                fail(v->name->at.source, "type.trait-payload", "The payload does not implement " + diagnosticCode(result.table.spelling(impl.identity)) + ".");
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
                            ) fail(v->name->at.source, "type.trait-payload", "A variant without a payload cannot supply a result of a type other than `void`.");
                        }
                    }
                    for (auto op : members.operators)
                        if (mentionsSelf(op)) fail(impl.at, "type.trait-forward", "Cannot forward an operator that uses `type(self)` outside its receiver.");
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
                            fail(impl.at, "type.trait-forward", "Cannot forward " + diagnosticCode(word) + ". It needs a receiver and cannot use `type(self)` elsewhere.");
                        continue;
                    }
                    if (def == impl.methods.end() && !fn.body) {
                        fail(impl.at, "type.trait-required", "The required method " + diagnosticCode(word) + " is missing.");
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
                    if (!fn.comptimeParameters && !runtimePacks(fn.parameters)) traitMethod(owner, impl, requirement, impl.at);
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
            const auto* impl = owner == deferred || owner == trait || validatingDefault() ? nullptr : implementation(concrete, runtimeType(trait));
            if (owner != deferred && owner != trait && !impl && !validatingDefault())
                return fail(at, "type.trait-missing", "This type does not implement the requested trait.");
            if ((!current || current->trait != trait) && !members.fieldVisible(name.symbol, at, interner))
                return fail(at, "type.private-field", "This trait member is private.");
            checked.trait = trait;
            checked.target = ref;
            if (dynamic) {
                const auto restriction = dispatchRestriction(ref);
                if (!restriction.empty())
                    return fail(at, "type.trait-pointer-member", diagnosticCode(interner.text(name.symbol)) + ": " + std::string(restriction));
                const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(ref));
                if (fn && runtimePacks(fn->parameters)) checked.builtin = "dispatch-pack";
                else {
                    const auto& layout = dispatchLayout(*result.table[trait].declaration);
                    const auto slot = std::ranges::find_if(layout.slots, [&](const auto& candidate) { return candidate == ref; });
                    checked.dispatchSlot = static_cast<std::size_t>(slot - layout.slots.begin());
                    if (fn) checked.builtin = "dispatch";
                }
            }
            if (it->second.kind == "requirement") {
                if (!bound) return fail(at, "type.trait-field", "A field requires a value.");
                if (const auto* record = membersOf(concrete)) {
                    const auto found = record->names.find(name.symbol);
                    if (found != record->names.end()) checked.target = *identityOf(found->second);
                }
                return requirementType(ref, owner, trait);
            }
            const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
            if (bound) {
                if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                    return fail(at, "type.static-receiver", "This function needs a declaration path.");
                const auto& self = fn.parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            checked.traitDeclaration = ref;
            if (owner == deferred) return deferred;
            if (fn.comptimeParameters || runtimePacks(fn.parameters)) {
                if (checkingDefinitions && impl) {
                    const auto method = impl->methods.find(name.symbol);
                    if (method != impl->methods.end()) checked.target = method->second;
                }
                checked.traitOwner = owner;
                return deferred;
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
            const ImplementedTrait* hidden = nullptr;
            if (entries) for (const auto& entry : *entries) {
                const auto& members = traits.at(*result.table[entry.identity].declaration).names;
                const auto it = members.find(name.symbol);
                if (it == members.end() || it->second.kind != "method") continue;
                if (!traitVisible(name.at.source, entry.identity)) {
                    hidden = &entry;
                    continue;
                }
                if (!entry.forwarded && !implementationEnabled(entry.implementation, owner)) continue;
                if (selected) return fail(
                    name.at.source,
                    "type.ambiguous-method",
                    "Ambiguous method between " + diagnosticCode(result.table.spelling(selected->identity)) + " and " + diagnosticCode(result.table.spelling(entry.identity)) + ".",
                    "Choose the trait explicitly, as in " + diagnosticCode(result.table.spelling(selected->identity)
                        + ":" + std::string(interner.text(name.symbol)) + "(value)") + "."
                );
                selected = &entry;
            }
            if (selected) return traitMember(checked, name, owner, selected->identity, true);
            const auto* members = membersOf(owner);
            if (!concreteType(owner) || (members && !members->completeBody)) return deferred;
            if (hidden) {
                const auto trait = declarationOf(hidden->identity);
                const auto& scope = index.graph.files.at(name.at.source.file);
                const auto origin = index.graph.files.at(trait.file).module;
                const auto traitName = result.table[hidden->identity].name;
                const auto visibility = typeVisibility(hidden->identity);
                std::string help;
                if (visibility != Visibility::Private && scope.module == origin)
                    help = "Import the trait or call " + diagnosticCode("module:" + traitName + ":" + std::string(interner.text(name.symbol)) + "(value)") + ".";
                else if (visibility == Visibility::Exported) help = "Import the trait that declares this method.";
                if (!help.empty())
                    return fail(name.at.source, "type.unknown-member", "Trait " + diagnosticCode(traitName) + " is outside this file's scope.",
                        std::move(help), {{typeDeclarationSite(trait), "Trait declared here"}});
            }
            return fail(name.at.source, "type.unknown-member", "This type does not declare the requested member.", privateTypeHelp(owner));
        }

        inline std::string privateTypeHelp(ID owner) const {
            if (result.table[owner].form != TypeForm::Nominal || typeVisibility(owner) != Visibility::Private) return {};
            const auto ref = declarationOf(owner);
            const auto& syntax = syntaxOf(ref);
            const auto* record = std::get_if<TypeDecl>(&syntax);
            const auto* enumeration = std::get_if<EnumDecl>(&syntax);
            const auto name = record ? record->name : enumeration ? enumeration->name : std::nullopt;
            if (!name) return {};
            const auto& module = index.graph.modules[index.graph.files.at(ref.file).module.index];
            const auto found = module.names.find(name->symbol);
            if (found == module.names.end()) return {};
            const auto* other = std::get_if<DeclarationRef>(&found->second);
            if (!other || syntaxOf(*other).index() != syntax.index()) return {};
            return "If this is a block of the module's " + diagnosticCode(interner.text(name->symbol))
                + ", give it the same visibility as that type.";
        }

        inline bool includesTrait(ID alias, ID trait) const {
            const auto& shape = result.table[alias];
            if (shape.form != TypeForm::TraitCombination) return alias == trait;
            return std::ranges::any_of(shape.parts, [&](ID part) { return includesTrait(part, trait); });
        }

        inline bool traitVisible(SourceRange at, ID trait) {
            const auto& scope = index.graph.files.at(at.file);
            const auto declaration = declarationOf(trait);
            const auto namesTrait = [&](const auto& entry) {
                const auto* ref = std::get_if<DeclarationRef>(&entry.second);
                if (!ref) return false;
                if (ref->file == declaration.file && ref->declaration == declaration.declaration) return true;
                const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
                return alias && alias->trait && includesTrait(declarationType(*ref), trait);
            };
            if (std::ranges::any_of(scope.imports, namesTrait) || std::ranges::any_of(scope.names, namesTrait)) return true;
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

        inline void validateIteration(DeclarationRef ref, ID owner, ID signature, bool mut) {
            const auto& op = operatorDecl(ref);
            const auto at = op.operation.at.source;
            const auto& params = op.parameters.items;
            if (params.size() != 1 || !params.front().receiver || params.front().transfer || params.front().mutableReceiver != mut)
                fail(at, "type.iteration-receiver", "An iteration operator takes only the corresponding view receiver.");
            const auto iter = result.table[signature].parts.front();
            const auto item = iterationElement(iter, true);
            if (item == error || (mut && result.table[item].form != TypeForm::Mutable)) {
                fail(at, "type.iteration-result", mut ? "A mutable iteration operator must yield a non-nullable pointer with a mutable pointee."
                    : "An iteration operator must yield a non-nullable pointer.");
                return;
            }
            if (!mut) return;
            if (const auto read = ownOperator(owner, "in")) {
                const auto sig = operatorSignature(*read, owner);
                if (sig.index <= inferred.index) return;
                const auto other = iterationElement(result.table[sig].parts.front(), true);
                if (other != error && result.table.valueType(other) != result.table.valueType(item))
                    fail(at, "type.iteration-result", "The two iteration operators must yield pointers to the same element type.");
            }
        }

        inline void validateIndex(DeclarationRef ref, ID owner, ID sig) {
            const auto& op = operatorDecl(ref);
            if (!op.operation.spelling || sig.index <= inferred.index) return;
            const auto name = interner.text(*op.operation.spelling);
            if (name == "in" || name == "in!") {
                validateIteration(ref, owner, sig, name == "in!");
                return;
            }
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
                fail(at, "type.index-signature", "Expected the appropriate `self` receiver and a " + diagnosticCode(result.table.spelling(parameter)) + " parameter.");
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
            countInstance(at);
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

        struct ComparisonProbe {
            bool invalidCondition = false;
        };

        inline bool permitsComparisonOperator(DeclarationRef ref, ID owner, const std::vector<ID>& args,
            SourceRange at, ComparisonProbe* probe) {
            const auto& op = operatorDecl(ref);
            if (!probe || !op.condition) return true;
            const auto first = result.diagnostics.size();
            const auto value = evaluateCondition(ref, op.condition->expression, owner, op.comptimeParameters, args);
            const bool errors = std::ranges::any_of(result.diagnostics | std::views::drop(first),
                [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; });
            if (value == true && !errors) return true;
            probe->invalidCondition = value != false || errors;
            permits(ref, op.condition, {}, op.comptimeParameters, args, owner, at);
            return false;
        }

        inline OperatorMatch lookupOperator(
            SourceRange at,
            ID owner,
            std::string_view op,
            std::size_t count,
            std::size_t receiver,
            std::optional<ID> trait = {},
            ID conversion = deferred,
            bool builtinApplicable = true
        ) {
            if (result.table[owner].form == TypeForm::TraitSelf) {
                const auto required = result.table[owner].parts.front();
                if (trait && *trait != required) return {};
                const auto& operators = traits.at(*result.table[required].declaration).operators;
                return {findOperator(operators, op, count, receiver, conversion, owner, required), false, required};
            }
            if (!trait) {
                if (auto ref = ownOperator(owner, op, count, receiver, conversion)) return {ref};
                if (op == "if" || (builtinApplicable && builtinOperator(owner, op, count))) return {};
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
            const ComptimeArgumentList* explicitArgs = nullptr,
            ID expectedClosure = deferred,
            ComparisonProbe* probe = nullptr,
            const ExpansionFrame* operandFrame = nullptr
        ) {
            const auto ref = *match.ref;
            const auto& op = operatorDecl(ref);
            const auto spelling = op.operation.spelling ? interner.text(*op.operation.spelling) : std::string_view{};
            const bool iteration = spelling == "in" || spelling == "in!";
            if (!op.comptimeParameters) {
                if (explicitArgs) return fail(explicitArgs->at.source, "type.argument-count", "This operator has no compile-time parameters.");
                if (op.condition && (iteration || spelling == "==" || spelling == "<" || spelling == ">")
                    && result.table[owner].form != TypeForm::TraitSelf && concreteType(owner)) {
                    const auto sig = traitSignature(ref, owner, match.trait);
                    if (sig.index <= inferred.index) return sig;
                    const auto at = ast(file).exprs[id.index].source;
                    const auto concrete = runtimeType(owner);
                    const std::vector args{concrete};
                    const bool enabled = iteration ? permits(ref, op.condition, {}, {}, args, concrete, at)
                        : permitsComparisonOperator(ref, concrete, args, at, probe);
                    if (!enabled) return error;
                    if (match.trait) {
                        const auto* impl = implementation(concrete, runtimeType(*match.trait));
                        if (!impl) return fail(at, "type.trait-missing", "This type does not implement the requested trait.");
                        const auto& operators = traits.at(*result.table[impl->identity].declaration).operators;
                        const auto requirement = findOperator(operators, spelling, op.parameters.items.size(), receiver, deferred, concrete, impl->identity);
                        if (!requirement) return error;
                        const auto target = traitMethod(concrete, *impl, *requirement, at);
                        if (!target) return error;
                        match.ref = target->declaration;
                        match.instance = target->instance;
                    }
                    else match.instance = functionInstance(at, ref, args, runtimeType(sig), concrete);
                    return match.instance ? sig : error;
                }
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
                    actual == deferred ? std::nullopt : std::optional{actual},
                    operandFrame
                });
            }
            const auto signature = deduceSignature(file, id, fixedType(deferred), deduction, DeductionMode::Final, {}, owner, match.trait,
                rejected, expectedClosure, rejected ? SignatureUse::OperatorCandidate : SignatureUse::Call);
            if (signature.index <= inferred.index) return signature;
            if (!requirements(params, types, at, owner, match.trait, rejected)) return rejected ? deferred : error;
            if (validatingDefault()) return signature;
            const auto concrete = runtimeType(owner);
            for (auto& arg : types) arg = runtimeType(arg);
            if (match.trait) {
                const auto* impl = implementation(concrete, runtimeType(*match.trait));
                if (!impl) return fail(at, "type.trait-missing", "This type does not implement the requested trait.");
                const auto definition = impl->forwarded ? ref : implementingOperator(ref, concrete, *impl).value_or(ref);
                if (iteration && !permits(definition, operatorDecl(definition).condition, {}, op.comptimeParameters, types, concrete, at)) return error;
                if (!permitsComparisonOperator(definition, concrete, types, at, probe)) return error;
                const auto target = traitMethod(concrete, *impl, ref, at, types);
                if (!target) return error;
                match.ref = target->declaration;
                match.instance = target->instance;
            }
            else {
                if (iteration && !permits(ref, op.condition, {}, op.comptimeParameters, types, concrete, at)) return error;
                if (!permitsComparisonOperator(ref, concrete, types, at, probe)) return error;
                types.insert(types.begin(), concrete);
                match.instance = functionInstance(at, ref, types, runtimeType(signature), concrete);
                if (!match.instance) return error;
            }
            return signature;
        }

        inline std::optional<ID> operatorExpression(FileID file, ExprID id, std::string_view op, ID owner) {
            const auto at = ast(file).exprs[id.index].source;
            if (result.table[owner].form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            auto match = lookupOperator(at, owner, op, 1, 0);
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
            if (!match.ref) return {};
            ArgumentFailure rejected;
            const auto sig = selectOperator(file, id, match, owner, 0, {}, deferred, &rejected);
            if (rejected.parameter) return argumentFailure(at, rejected);
            if (sig == error) return error;
            if (sig.index <= inferred.index) return {};
            record(file, id).target = match.ref;
            record(file, id).instance = match.instance;
            return result.table[sig].parts.front();
        }

        inline std::optional<ID> probeOperand(FileID file, ExprID expr, ExpressionUse use = ExpressionUse::Value) {
            const bool previous = std::exchange(operandNeedsContext, false);
            const auto firstDiagnostic = result.diagnostics.size();
            const auto actual = expression(file, expr, {deferred, deferred, true}, false, use);
            const bool needsContext = std::exchange(operandNeedsContext, previous);
            if (needsContext && actual != error) {
                // A branch condition can fail even when its arms need the operand context.
                if (std::ranges::any_of(result.diagnostics | std::views::drop(firstDiagnostic),
                    [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; })) return error;
                return {};
            }
            return actual;
        }

        inline bool requiresOperandType(FileID file, ExprID operand) const {
            const auto& syntax = ast(file).exprs[ungroup(file, operand).index].syntax;
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) return interner.text(literal->spelling) == "void";
            return std::holds_alternative<InitializerExpr>(syntax);
        }

        // These operators have no operand that can gain a type from
        // substitution. The definition walk checks that the expression runs.
        inline bool hasUnboundDefinitionOperands(FileID file, ExprID id) {
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax))
                return interner.text(prefix->operation) != "dup" && requiresOperandType(file, prefix->operand);
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax)) return requiresOperandType(file, postfix->operand);
            const auto pair = [&](ExprID left, ExprID right) {
                const bool untypedLeft = requiresOperandType(file, left), untypedRight = requiresOperandType(file, right);
                return (untypedLeft && (untypedRight || literals(file).matches(right))) || (untypedRight && literals(file).matches(left));
            };
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) return pair(binary->left, binary->right);
            if (const auto* compare = std::get_if<ComparisonExpr>(&syntax)) {
                const auto* left = std::get_if<ExprID>(&compare->left);
                const auto* right = std::get_if<ExprID>(&compare->right);
                return left && right && pair(*left, *right);
            }
            return false;
        }

        inline ID checkOperatorOperand(FileID file, ExprID expr, std::optional<ID> actual, ID want, ExpressionUse use) {
            if (!actual) return expression(file, expr, fixedType(want), true, use);
            const auto& checked = record(file, expr);
            if (checked.type == *actual && checked.expected == result.table.valueType(want)) return *actual;
            return finish(file, expr, *actual, want, true);
        }

        inline ID knownOperatorSignature(DeclarationRef ref, ID owner) {
            if (auto it = result.operatorInstances.find({ref.file, ref.declaration.index, owner}); it != result.operatorInstances.end())
                return result.instances[it->second].signature;
            if (auto it = result.operatorSignatures.find({ref.file, ref.declaration.index}); it != result.operatorSignatures.end()
                && ownerType(ref.file, ref.declaration) == owner) return it->second;
            return deferred;
        }

        struct BinaryOperand {
            ExprID expression;
            std::optional<ID> type;
            const ExpansionFrame* expansion;
            bool numberLiteral;
        };

        template<typename Apply>
        inline decltype(auto) withOperand(const BinaryOperand& operand, Apply apply) {
            return operand.expansion ? inExpansion(*operand.expansion, apply) : apply();
        }

        inline bool hasPointerArithmetic(ID pointer) {
            const auto element = result.table[pointer].parts.front();
            if (result.table.pointedTrait(pointer) != deferred || incompleteCType(element) || genericDeclaration(result.table.valueType(element)))
                return false;
            std::set<ID> visiting;
            return !zeroSize(element, visiting);
        }

        inline bool binaryBuiltinOperands(std::string_view op, ID left, ID right) {
            const auto& a = result.table[left];
            const auto& b = result.table[right];
            if (left == deferred || right == deferred || a.form == TypeForm::Parameter || b.form == TypeForm::Parameter) return true;
            if (op == "<<" || op == ">>") return integerType(left) && integerType(right) && b.name.starts_with('u');
            if (op == "+" || op == "-") {
                const auto offset = [&](ID id) {
                    return integerType(id) && TypeTable::width(result.table[id].name) <= TypeTable::width(result.table[result.table.primitive("usize")].name);
                };
                if (a.form == TypeForm::Pointer)
                    return (offset(right) || (op == "-" && left == right)) && hasPointerArithmetic(left);
                if (b.form == TypeForm::Pointer) return op == "+" && offset(left) && hasPointerArithmetic(right);
            }
            if (a.form != TypeForm::Primitive || b.form != TypeForm::Primitive) return false;
            if (op == "%" || op == "&" || op == "|" || op == "^") {
                if (!integerType(left) || !integerType(right)) return false;
            }
            else if (!TypeTable::width(a.name) || !TypeTable::width(b.name)) return false;
            return result.table.accepts(left, right, false) || result.table.accepts(right, left, false);
        }

        inline bool binaryBuiltinArgument(FileID file, ID owner, std::string_view op, std::size_t receiver, const BinaryOperand& other) {
            if (!builtinOperator(owner, op, 2)) return false;
            const auto accepts = [&](TypeChecker& checker, ID actual) {
                return actual != error && checker.binaryBuiltinOperands(op, receiver ? actual : owner, receiver ? owner : actual);
            };
            if (other.type) return accepts(*this, *other.type);
            if (other.numberLiteral) {
                return withOperand(other, [&] {
                    const auto& type = result.table[owner];
                    auto numbers = literals(file);
                    if (type.form == TypeForm::Pointer) {
                        return (op == "+" || !receiver) && (numbers.fits(other.expression, result.table.primitive("usize"))
                            || numbers.fits(other.expression, result.table.primitive("isize"))) && hasPointerArithmetic(owner);
                    }
                    if (op == "<<" || op == ">>") {
                        if (receiver && !type.name.starts_with('u')) return false;
                        if (!receiver) return numbers.fits(other.expression, result.table.primitive("u" + std::to_string(TypeTable::width(type.name))));
                    }
                    return numbers.fits(other.expression, owner);
                });
            }
            const auto kind = argumentKind(file, other.expression);
            if (kind == ArgumentKind::Contextual || kind == ArgumentKind::Quoted) return false;
            return checkingTrial([&](TypeChecker& trial) {
                return trial.withOperand(other, [&] { return accepts(trial, trial.expression(file, other.expression)); });
            });
        }

        inline OperatorMatch lookupBinaryOperator(FileID file, SourceRange at, ID owner, std::string_view op, std::size_t receiver,
            const BinaryOperand& other) {
            return lookupOperator(at, owner, op, 2, receiver, {}, deferred, binaryBuiltinArgument(file, owner, op, receiver, other));
        }

        inline ID binaryOperatorForm(FileID file, ExprID id, std::string_view op, const BinaryOperand& self, const BinaryOperand& other,
            std::size_t receiver, ArgumentFailure& rejected, bool& foundForm, std::optional<OperatorMatch> candidate) {
            const auto owner = self.type ? *self.type : withOperand(self, [&] { return expression(file, self.expression); });
            if (owner.index <= inferred.index) return owner;
            const auto at = ast(file).exprs[id.index].source;
            auto match = candidate ? *candidate : lookupBinaryOperator(file, at, owner, op, receiver, other);
            foundForm = match.ref.has_value() || match.ambiguous;
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
            if (!match.ref) return deferred;
            const bool generic = operatorDecl(*match.ref).comptimeParameters.has_value();
            const auto sig = selectOperator(file, id, match, owner, receiver, other.expression, other.type.value_or(deferred),
                &rejected, nullptr, deferred, nullptr, other.expansion);
            if (sig.index <= inferred.index) return sig;
            if (!generic) {
                const auto want = result.table[sig].parts[receiver ? 1 : 2];
                if (withOperand(other, [&] { return checkOperatorOperand(file, other.expression, other.type, want, ExpressionUse::Value); }) == error)
                    return error;
            }
            record(file, id).target = match.ref;
            record(file, id).instance = match.instance;
            return result.table[sig].parts.front();
        }

        inline std::optional<ID> binaryOverload(FileID file, ExprID id, std::string_view op, const BinaryOperand& left,
            const BinaryOperand& right, std::optional<Diagnostic>& rejected) {
            const auto at = ast(file).exprs[id.index].source;
            for (std::size_t receiver = 0; receiver < 2; ++receiver) {
                const auto& self = receiver ? right : left;
                const auto& other = receiver ? left : right;
                if (self.numberLiteral || self.type == deferred) continue;
                std::optional<OperatorMatch> candidate;
                if (self.type) {
                    const auto match = lookupBinaryOperator(file, at, *self.type, op, receiver, other);
                    if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
                    if (!match.ref) continue;
                    const auto sig = knownOperatorSignature(*match.ref, *self.type);
                    if (sig.index > inferred.index && !operatorDecl(*match.ref).comptimeParameters) {
                        const auto want = result.table[sig].parts[receiver ? 1 : 2];
                        const auto fits = other.type ? std::optional{result.table.accepts(want, *other.type, true)
                            || (checkingDefinitions && matchDependentArrays(result.table.valueType(want), *other.type))}
                            : withOperand(other, [&] { return compatibleLiteral(file, other.expression, want, false); });
                        if (other.type && fits == false) continue;
                        if (fits == true) {
                            ArgumentFailure unused;
                            bool foundForm = false;
                            return binaryOperatorForm(file, id, op, self, other, receiver, unused, foundForm, match);
                        }
                    }
                    candidate = match;
                }
                auto [viable, diagnostic] = checkingTrial([&](TypeChecker& trial) {
                    ArgumentFailure failure;
                    bool foundForm = false;
                    const auto type = trial.binaryOperatorForm(file, id, op, self, other, receiver, failure, foundForm, candidate);
                    if (failure.parameter) trial.argumentFailure(at, failure);
                    const auto& diagnostics = trial.result.diagnostics;
                    const auto issue = std::ranges::find(diagnostics, DiagnosticSeverity::Error, &Diagnostic::severity);
                    return std::pair{type.index > inferred.index && issue == diagnostics.end(),
                        !foundForm || issue == diagnostics.end() ? std::nullopt : std::optional{*issue}};
                });
                if (viable) {
                    ArgumentFailure unused;
                    bool foundForm = false;
                    return binaryOperatorForm(file, id, op, self, other, receiver, unused, foundForm, candidate);
                }
                if (diagnostic && diagnostic->code == "type.declaration-condition") return fail(std::move(*diagnostic));
                if (!rejected && diagnostic && (!other.type || diagnostic->code == "type.constraint" || diagnostic->code == "type.deduction-missing"
                    || diagnostic->code == "type.ambiguous-operator" || diagnostic->code == "type.deduction-conflict"))
                    rejected = std::move(diagnostic);
            }
            return {};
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
            return fail(ast(file).exprs[expr.index].source, "type.condition", "A condition requires a value with `op if`.");
        }

        inline std::string_view dispatchRestriction(DeclarationRef ref) const {
            const auto& syntax = syntaxOf(ref);
            if (std::holds_alternative<FieldRequirementDecl>(syntax))
                return mentionsSelf(ref) ? "The field type depends on `type(self)`." : "";
            const auto& fn = std::get<FunctionDecl>(syntax);
            if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                return "A static function has no receiver.";
            if (fn.parameters.items.front().transfer)
                return "A trait pointer cannot transfer ownership of its pointee.";
            if (fn.comptimeParameters) return "The method has compile-time parameters of its own.";
            if (mentionsSelf(ref)) return "The method signature depends on `type(self)`.";
            return {};
        }

        struct DispatchLayout {
            std::vector<DeclarationRef> slots;
            std::size_t fields = 0;
        };

        std::map<Site, DispatchLayout> dispatchLayouts;

        inline const DispatchLayout& dispatchLayout(Site trait) {
            auto [entry, inserted] = dispatchLayouts.try_emplace(trait);
            auto& layout = entry->second;
            if (!inserted) return layout;
            const auto& members = traits.at(trait);
            const auto add = [&](DeclarationRef ref) {
                if (dispatchRestriction(ref).empty()) layout.slots.push_back(ref);
            };
            for (auto ref : members.fields) add(ref);
            layout.fields = layout.slots.size();
            for (const auto& [name, member] : members.names)
                if (member.kind == "method") {
                    const auto ref = *identityOf(member);
                    if (!runtimePacks(std::get<FunctionDecl>(syntaxOf(ref)).parameters)) add(ref);
                }
            return layout;
        }

        struct PackedDispatch {
            DeclarationRef method;
            ID signature;
            std::vector<std::size_t> parameterSlots;
            SourceRange at;
        };
        std::map<ID, std::vector<PackedDispatch>> packedDispatch;
        std::set<std::pair<ID, ID>> failedDispatchTables;

        inline ID dispatchSignature(ID signature, ID owner, bool writable) {
            auto shape = result.table[signature];
            shape.parts[1] = bindingType(owner, writable);
            return result.table.intern(std::move(shape));
        }

        inline std::size_t packedDispatchSlot(ID trait, DeclarationRef method, ID signature, const std::vector<std::size_t>& slots, SourceRange at) {
            auto& entries = packedDispatch[trait];
            const auto existing = std::ranges::find_if(entries, [&](const auto& entry) {
                return entry.method == method && entry.signature == signature && entry.parameterSlots == slots;
            });
            const auto index = static_cast<std::size_t>(existing - entries.begin());
            if (existing == entries.end()) entries.push_back({method, signature, slots, at});
            return dispatchLayout(*result.table[trait].declaration).slots.size() + index;
        }

        // A runtime pack has a different native signature for each distribution.
        // Every implementation of this trait uses the same slot for that signature.
        inline void completePackedDispatch() {
            if (packedDispatch.empty()) return;
            for (auto& [key, table] : result.dispatchTables) {
                const auto [owner, trait] = key;
                const auto entries = packedDispatch.find(trait);
                if (entries == packedDispatch.end() || failedDispatchTables.contains(key)) continue;
                const auto& layout = dispatchLayout(*result.table[trait].declaration);
                const auto first = table.fields.size() + table.methods.size() - layout.slots.size();
                if (first == entries->second.size()) continue;
                const auto* impl = implementation(owner, trait);
                for (std::size_t i = first; i < entries->second.size(); ++i) {
                    const auto entry = entries->second[i];
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(entry.method));
                    const auto signature = dispatchSignature(entry.signature, owner, fn.parameters.items.front().mutableReceiver);
                    const auto target = impl ? traitMethod(owner, *impl, entry.method, entry.at, {}, signature, entry.parameterSlots) : std::nullopt;
                    if (!target) {
                        failedDispatchTables.insert(key);
                        fail(entry.at, "type.trait-pointer-member", "The dispatch table could not instantiate this runtime parameter pack.");
                        break;
                    }
                    table.methods.push_back(*target);
                }
            }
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
            const auto& layout = dispatchLayout(*result.table[trait].declaration);
            DispatchTable table;
            for (std::size_t i = 0; i < layout.fields; ++i) {
                const auto& field = std::get<FieldRequirementDecl>(syntaxOf(layout.slots[i]));
                if (!field.name) return false;
                table.fields.emplace_back(interner.text(field.name->symbol));
            }
            for (std::size_t i = layout.fields; i < layout.slots.size(); ++i) {
                const auto method = traitMethod(owner, *impl, layout.slots[i], at);
                if (!method) return false;
                table.methods.push_back(*method);
            }
            result.dispatchTables.emplace(key, std::move(table));
            return true;
        }

        inline bool knownTypePattern(ID id) const {
            if (id.index <= inferred.index) return false;
            const auto& type = result.table[id];
            return std::ranges::all_of(type.parts, [&](ID part) { return knownTypePattern(part); })
                && std::ranges::all_of(type.captures, [&](ID capture) { return knownTypePattern(capture); });
        }

        inline ID conversion(FileID file, ExprID id, const ConversionExpr& cast, Expected expected) {
            auto target = type(file, cast.target);
            const bool inferTarget = target == inferred;
            const auto at = ast(file).exprs[id.index].source;
            if (target == inferred) {
                if (expected.type == inferred || expected.type == deferred) return fail(at, "type.cast-target", "The context must determine the target of `as auto`.");
                target = expected.type;
            }
            if (result.table.inferredArray(target)) return fail(at, "type.array-length", "A cast target needs fixed array lengths.");
            if (result.table[target].form == TypeForm::Mutable)
                return fail(at, "type.cast-mutability", "Choose binding mutability in the declaration.");
            const auto source = expression(file, cast.operand, fixedType(literals(file).matches(cast.operand) ? target : deferred));
            if (source == error || target == error) return error;
            if (source == deferred || target == deferred) return deferred;
            if (result.table[source].name == "^") return source;
            // An instantiation can make unrelated type expressions equal.
            // Compare the types before substituting the enclosing arguments.
            const auto pattern = inferTarget ? expected.pattern : writtenPattern(file, cast.target, target);
            if (current) local.expressionPatterns[patternSite(file, id.index)] = pattern;
            if (source == target && !literals(file).matches(cast.operand)
                && knownTypePattern(pattern) && expressionPattern(file, cast.operand) == pattern)
                result.diagnostics.push_back({"type.redundant-cast", "This value already has the target type.", at, {}, DiagnosticSeverity::Warning});
            const auto& from = result.table[source];
            const auto& to = result.table[target];
            if (result.table.sameShape(source, target)) {
                record(file, id).constantBits = record(file, cast.operand).constantBits;
                record(file, id).unevaluatedConstant = record(file, cast.operand).unevaluatedConstant;
                return target;
            }
            if (TypeTable::width(from.name) && TypeTable::width(to.name)) {
                if (const auto bits = record(file, cast.operand).constantBits)
                    record(file, id).constantBits = result.table.convertBits(*bits, source, target);
                record(file, id).unevaluatedConstant = record(file, cast.operand).unevaluatedConstant;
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
            return fail(at, "type.cast", "Cannot convert " + diagnosticCode(result.table.spelling(source)) + " to " + diagnosticCode(result.table.spelling(target)) + " with `as`.");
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
                return fail(at, "type.trait-value", "A trait has no standalone runtime value.", "Use a trait pointer.");
            if (genericDeclaration(value))
                return fail(at, "type.deduction-missing", "Use a concrete instantiation of this type.");
            if (!incompleteCType(id)) return id;
            const auto site = *result.table[result.table.valueType(id)].declaration;
            return fail(at, "type.c-incomplete", "An incomplete C type can only be used behind a pointer.", {}, {{index.cImports.origins.at(site), "C declaration"}});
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

        static inline bool constantNumber(const TypedExpression& expression) {
            return expression.constantBits.has_value() || expression.unevaluatedConstant;
        }

        inline ID constantOperationFailure(FileID file, ExprID id, ID type, std::string code, std::string message) {
            if (!shortCircuited) return fail(ast(file).exprs[id.index].source, std::move(code), std::move(message));
            record(file, id).unevaluatedConstant = true;
            return type;
        }

        inline ID foldedBinary(FileID file, ExprID id, const TypedExpression& left, ExprID rhs, std::string_view op, ID value) {
            const auto& right = record(file, rhs);
            if (!left.constantBits || !right.constantBits) {
                record(file, id).unevaluatedConstant = constantNumber(left) && constantNumber(right);
                return value;
            }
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
            if (!bits) return constantOperationFailure(file, id, value, "type.integer-operation",
                "This constant integer operation exceeds its range or divides by zero.");
            record(file, id).constantBits = bits;
            return value;
        }

        inline ID binaryType(FileID file, ExprID id, ExprID lhs, ExprID rhs, std::string_view op, std::optional<ID> placeType = {},
            const ExpansionFrame* leftFrame = nullptr) {
            const auto inLeft = [&](auto action) -> decltype(auto) { return leftFrame ? inExpansion(*leftFrame, action) : action(); };
            if (op == "&&" || op == "||") {
                const auto left = placeType ? *placeType : inLeft([&] { return condition(file, lhs, expression(file, lhs)); });
                const auto a = inLeft([&] { return knownCondition(file, lhs); });
                const bool decisive = a && *a != (op == "&&");
                const auto right = [&] {
                    struct Restore {
                        bool& field;
                        bool previous;
                        ~Restore() { field = previous; }
                    } restore{shortCircuited, std::exchange(shortCircuited, shortCircuited || (leftFrame && decisive))};
                    return condition(file, rhs, expression(file, rhs));
                }();
                if (left == error || right == error) return error;
                if (leftFrame && (left == deferred || right == deferred)) return deferred;
                const auto b = knownCondition(file, rhs);
                const auto unevaluated = [&](ExprID expr) {
                    const auto& checked = record(file, expr);
                    return !checked.condition && checked.unevaluatedConstant;
                };
                if (a && b) record(file, id).constantBits = op == "&&" ? *a && *b : *a || *b;
                else if (decisive && unevaluated(rhs)) record(file, id).constantBits = a;
                else if ((a || inLeft([&] { return unevaluated(lhs); })) && (b || unevaluated(rhs)))
                    record(file, id).unevaluatedConstant = true;
                return result.table.primitive("bool");
            }
            const OperatorOperandScope reuse{*this, ast(file).exprs[id.index].source};
            const bool leftLiteral = !placeType && inLeft([&] { return literals(file).matches(lhs); });
            const bool rightLiteral = literals(file).matches(rhs);
            const auto lhsType = placeType ? placeType : leftLiteral ? std::nullopt : inLeft([&] { return probeOperand(file, lhs); });
            const auto rhsType = rightLiteral ? std::nullopt : probeOperand(file, rhs);
            if (lhsType == error || rhsType == error) return error;
            const auto diverges = [&](std::optional<ID> type) { return type && result.table[*type].name == "^"; };
            const auto traitObject = [&](std::optional<ID> type) { return type && result.table[*type].form == TypeForm::TraitImplementation; };
            if (diverges(lhsType) || diverges(rhsType)) return result.table.primitive("^");
            if (traitObject(lhsType) || traitObject(rhsType))
                return fail(ast(file).exprs[id.index].source, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            std::optional<Diagnostic> rejected;
            if (auto value = binaryOverload(file, id, op, {lhs, lhsType, leftFrame, leftLiteral}, {rhs, rhsType, nullptr, rightLiteral}, rejected))
                return *value;
            if (rejected) return fail(std::move(*rejected));
            auto left = lhsType ? *lhsType : leftLiteral ? deferred : inLeft([&] { return expression(file, lhs, unboundOperand()); });
            auto right = rhsType ? *rhsType : rightLiteral ? deferred : expression(file, rhs, unboundOperand());
            if (left == error || right == error) return error;
            if (diverges(left) || diverges(right)) return result.table.primitive("^");
            if (traitObject(left) || traitObject(right))
                return fail(ast(file).exprs[id.index].source, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            const auto noOperator = [&](SourceRange at) {
                auto message = "Operator " + diagnosticCode(op) + " is not defined for these operands";
                if (left.index > inferred.index && right.index > inferred.index) {
                    message = "Operator " + diagnosticCode(op) + " is not defined for " + diagnosticCode(result.table.spelling(left))
                        + " and " + diagnosticCode(result.table.spelling(right));
                }
                return fail(at, "type.binary-operator", message + ".");
            };
            const auto at = ast(file).exprs[id.index].source;
            if ((left == deferred && !leftLiteral) || (right == deferred && !rightLiteral)) {
                if (lhsType == deferred || rhsType == deferred || (left != deferred && !concreteType(left))
                    || (right != deferred && !concreteType(right))) return deferred;
                return noOperator(at);
            }
            const auto known = leftLiteral ? right : left;
            const auto pointerLike = [&](ID value) {
                const auto& shape = result.table[value];
                return shape.form == TypeForm::Pointer || (shape.form == TypeForm::Nullable && result.table[shape.parts.front()].form == TypeForm::Pointer);
            };
            if ((pointerLike(left) || pointerLike(right)) && (op == "+" || op == "-")) {
                if (leftLiteral) left = inLeft([&] { return expression(file, lhs); });
                if (rightLiteral) right = expression(file, rhs);
                const auto ptr = pointerLike(left) ? left : right;
                if (pointerAccess(ptr, ast(file).exprs[lhs.index].source) == error) return error;
                if (left == right && op == "-") return result.table.primitive("isize");
                auto offset = pointerLike(left) ? right : left;
                if (integerType(offset) && (pointerLike(left) || op == "+")) {
                    const auto offsetID = pointerLike(left) ? rhs : lhs;
                    if (!(pointerLike(left) ? pointerOffset(file, offsetID, offset) : inLeft([&] { return pointerOffset(file, offsetID, offset); }))) return error;
                    return ptr;
                }
                if (offset == deferred || offset == error) return offset;
                return fail(ast(file).exprs[rhs.index].source, "type.pointer-offset", "Use an integer offset or subtract pointers of the same type.");
            }
            if (known == deferred) return noOperator(at);
            if (result.table[known].form != TypeForm::Primitive || !TypeTable::width(result.table[known].name)) {
                if (!concreteType(known) || (membersOf(known) && !membersOf(known)->completeBody)) return deferred;
                return noOperator(at);
            }
            if (op == "<<" || op == ">>") {
                if (leftLiteral) left = inLeft([&] { return expression(file, lhs, fixedType(known)); });
                if (result.table[left].name.starts_with('f')) return fail(ast(file).exprs[lhs.index].source, "type.literal-integer", "The shifted operand must be an integer.");
                if (rightLiteral) right = expression(file, rhs, fixedType(result.table.primitive("u" + std::to_string(TypeTable::width(result.table[left].name)))));
                if (left == error || right == error) return error;
                if (right == deferred) return deferred;
                if (!result.table[right].name.starts_with('u')) return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "A typed shift count must be unsigned.");
                const auto count = record(file, rhs).constantBits;
                if (!wrapping && count && *count >= TypeTable::width(result.table[left].name)) {
                    if (shortCircuited && constantNumber(inLeft([&]() -> const TypedExpression& { return record(file, lhs); }))) {
                        record(file, id).unevaluatedConstant = true;
                        return left;
                    }
                    return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "The shift count must be smaller than the operand width.");
                }
                return foldedBinary(file, id, inLeft([&]() -> const TypedExpression& { return record(file, lhs); }), rhs, op, left);
            }
            if (op != "+" && op != "-" && op != "*" && op != "/" && op != "%" && op != "&" && op != "|" && op != "^") return deferred;
            if (leftLiteral) left = inLeft([&] { return expression(file, lhs, fixedType(known)); });
            if (rightLiteral) right = expression(file, rhs, fixedType(known));
            if (left == error || right == error) return error;
            if (left == deferred || right == deferred) return deferred;
            if (result.table[right].form != TypeForm::Primitive || !TypeTable::width(result.table[right].name)) {
                if (!concreteType(right) || (membersOf(right) && !membersOf(right)->completeBody)) return deferred;
                return noOperator(ast(file).exprs[rhs.index].source);
            }
            if ((op == "%" || op == "&" || op == "|" || op == "^") && (result.table[left].name.starts_with('f') || result.table[right].name.starts_with('f')))
                return fail(ast(file).exprs[rhs.index].source, "type.literal-integer", "This operator requires integer operands.");
            if (result.table.accepts(left, right, false)) {
                finish(file, rhs, right, left, false);
                return foldedBinary(file, id, inLeft([&]() -> const TypedExpression& { return record(file, lhs); }), rhs, op, left);
            }
            if (result.table.accepts(right, left, false)) {
                inLeft([&] { return finish(file, lhs, left, right, false); });
                return foldedBinary(file, id, inLeft([&]() -> const TypedExpression& { return record(file, lhs); }), rhs, op, right);
            }
            return fail(ast(file).exprs[rhs.index].source, "type.mismatch", "These numeric operands have no common type.");
        }

        inline ID indexOperatorSignature(FileID file, ExprID id, OperatorMatch& match, ID owner, ExprID index, ID argument) {
            if (!checkingDefinitions || concreteType(owner) || result.table[owner].form == TypeForm::TraitSelf)
                return selectOperator(file, id, match, owner, 0, index, argument);
            const auto& op = operatorDecl(*match.ref);
            if (match.trait || op.condition || op.comptimeParameters || !op.result) return deferred;
            return specializeType(owner, memberSignature(*match.ref, *op.result, op.parameters, owner));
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
                        const auto sig = indexOperatorSignature(file, id, match, owner, index->index, result.table.primitive("usize"));
                        if (sig.index <= inferred.index) return false;
                        checked.target = match.ref;
                        checked.instance = match.instance;
                    }
                    checked.provisionalIndex = false;
                }
                id = index->operand;
            }
        }

        inline bool mutableStorage(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index];
            if (category(file, id) == ValueCategory::Prvalue) return true;
            if (const auto* fold = std::get_if<FoldExpr>(&node.syntax); fold && record(file, id).foldPatterns.size() == 1) {
                if (const auto* operand = std::get_if<ExprID>(&fold->operand)) {
                    const ExpansionFrame frame{record(file, id).foldPatterns.front()};
                    return inExpansion(frame, [&] { return mutableStorage(file, *operand); });
                }
            }
            if (const auto* member = std::get_if<MemberExpr>(&node.syntax); member && !member->dereference) return mutableStorage(file, member->operand);
            if (const auto* index = std::get_if<IndexExpr>(&node.syntax)) {
                if (const auto selected = record(file, id).packElement) {
                    const auto pack = packBinding(operandName(file, index->operand), true);
                    return result.table[pack].form == TypeForm::Pack && result.table[result.table[pack].parts[*selected]].form == TypeForm::Mutable;
                }
                const auto& container = result.table[record(file, index->operand).type];
                if (container.form == TypeForm::Array) return mutableStorage(file, index->operand);
                if (container.form == TypeForm::Slice || container.form == TypeForm::Pointer) return result.table[container.parts.front()].form == TypeForm::Mutable;
                if (auto target = record(file, id).target) {
                    const auto& params = operatorDecl(*target).parameters.items;
                    return !params.empty() && params.front().mutableReceiver;
                }
            }
            if (const auto* name = use(file, id)) {
                if (selectedPackElement(*name)) return result.table[packBinding(name)].form == TypeForm::Mutable;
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
                if (result.table[owner].form != TypeForm::Pointer) return fail(name.at.source, "type.member-pointer", "The `->` operator requires a non-nullable pointer.");
                owner = result.table.valueType(result.table[owner].parts.front());
            }
            const auto& shape = result.table[owner];
            if (floatingType(owner) && interner.text(name.symbol) == "toBits") {
                checked.receiver = "self";
                checked.builtin = "toBits";
                return callableType({TypeForm::Closure, {}, {floatBitsType(owner)}});
            }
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
                return item.payload ? specializeType(owner, type(ref->file, *item.payload), item.at.source) : error;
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
                if (fn.comptimeParameters || runtimePacks(fn.parameters) || (!checkingDefinitions && !concreteType(owner))) return deferred;
                return instantiateMethod(file, id, ast(file).exprs[id.index].source, *ref, fn, owner);
            }
            if (it->second.kind == "field") return specializeType(owner, declarationType(*ref), fieldBinding(*ref).at.source);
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

        inline bool hasUnboundArgument(SourceRange at) {
            const auto uses = parameterUses.find(at.file);
            if (uses == parameterUses.end()) return false;
            auto it = std::ranges::lower_bound(uses->second, at.begin, {}, [](const NameUse* use) { return use->range.begin; });
            for (; it != uses->second.end() && (*it)->range.begin < at.end; ++it) {
                const auto& use = **it;
                if (use.range.end > at.end) continue;
                const auto binding = *use.target.binding;
                const auto& bindings = lexicalBindings(use);
                const auto value = bindings.find({binding.file, binding.begin});
                if (value != bindings.end() && !concreteType(specializeBinding(value->second, use.range))) return true;
            }
            return false;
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
            for (const auto& param : parameters.items) {
                if (!param.type || param.defaults.empty()) continue;
                const auto previous = std::exchange(readingPackPattern, param.pack);
                const auto expected = type(file, *param.type);
                readingPackPattern = previous;
                for (auto expr : param.defaults) checkGenericDefault(file, expr, expected);
            }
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

            checkEvaluation(at);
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
                const auto target = ungroup(file, call->callee);
                const auto ready = [&](ExprID arg) {
                    return knownValue(file, arg, deferred) != deferred || pendingConstant(file, arg);
                };
                if (checked.builtin == "toBits")
                    if (const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[target.index].syntax))
                        return !member->dereference && ready(member->operand);
                if (checked.builtin == "fromBits" || checked.builtin == "toBits")
                    return checked.arguments && checked.arguments->size() == 1 && ready(checked.arguments->front().value);
                const auto* callee = use(file, target);
                if (!callee || callee->target.kind != "reflection" || !callee->name || interner.text(*callee->name) != "tag_of") return false;
                return std::ranges::all_of(call->arguments.items, [&](const auto& arg) { return arg.value && ready(*arg.value); });
            }
            return false;
        }

        // Diagnose unconditional runtime inputs even when a constant is never instantiated.
        inline bool runtimeInput(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto target = ungroup(file, call->callee);
                const auto& checked = record(file, id);
                if (checked.builtin == "toBits")
                    if (const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[target.index].syntax))
                        return member->dereference || runtimeInput(file, member->operand);
                if (checked.builtin == "fromBits" || checked.builtin == "toBits")
                    return std::ranges::any_of(call->arguments.items, [&](const auto& arg) { return arg.value && runtimeInput(file, *arg.value); });
                const auto* callee = use(file, target);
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
                if (params.items[i].defaults.empty() && !params.items[i].pack)
                    return fail(at, "type.constant-arguments", "Supply the missing compile-time argument.");
                arguments[i] = defaultArgument(params, *generic, arguments, i);
                if (arguments[i].index <= inferred.index) return arguments[i];
            }
            const auto lexical = environment(definition.source, ref.declaration);
            const std::optional<std::size_t> parent = lexical.instance ? std::optional{lexical.id} : std::nullopt;
            if (!std::ranges::all_of(arguments, [&](ID argument) { return concreteType(argument); })) return deferred;
            auto [cached, fresh] = constantInstances.try_emplace({site, parent, arguments});
            if (fresh) {
                // A failed constant has a cache slot of its own. Propagate
                // the error through its callers and keep checking other uses.
                if (auto limit = evaluationLimit(constantUse.value_or(at))) {
                    cached->second.value = fail(std::move(*limit));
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

        inline SourceRange initializerSite(SourceRange at, const InitializerExpr& init) const {
            if (current && currentID < result.instances.size() && current == &result.instances[currentID]
                && std::ranges::any_of(init.items, &InitializerItem::expansion)) {
                const auto call = instanceUses.find(currentID);
                if (call != instanceUses.end()) return call->second;
            }
            return closing(at);
        }

        inline ID initializer(FileID file, ExprID id, const InitializerExpr& init, Expected context) {
            const auto expected = context.type;
            const auto at = ast(file).exprs[id.index].source;
            record(file, id).shorthands.clear();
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
                if ((expected == deferred && (context.allowUntyped || evaluatingDefault)) || shape.form == TypeForm::Parameter) return deferred;
                return fail(at, "type.initializer", "An initializer list requires a known compound or array type.");
            }
            if (init.named && !members) return fail(at, "type.array-initializer", "Use a positional initializer for an array.");
            if (!init.named && members && !members->positional)
                return fail(at, "type.positional-initializer", "This type requires named field initializers.");
            std::vector<std::pair<InitializerItem, ExpansionFrame>> initializers;
            for (const auto& item : init.items) {
                if (!item.expansion) initializers.emplace_back(item, expansionContext());
                else {
                    if (!item.value || init.named) return fail(item.at.source, "type.pack-expansion", "A pack expansion requires a positional initializer.");
                    const auto before = result.diagnostics.size();
                    const auto frames = expand(item.at.source);
                    if (!frames) return before == result.diagnostics.size() ? deferred : error;
                    for (const auto& frame : *frames) initializers.emplace_back(item, frame);
                }
            }
            auto& lowered = record(file, id).initializers;
            lowered.emplace();
            for (const auto& [item, frame] : initializers) lowered->emplace_back(item, frame.path);
            std::set<Site> supplied;
            std::vector<std::uint64_t> counts;
            std::uint64_t explicitCount = 0;
            std::optional<std::uint64_t> capacity = members ? std::optional<std::uint64_t>{members->fields.size()} : shape.length;
            for (const auto& [item, frame] : initializers) {
                std::uint64_t count = item.spread ? 0 : 1;
                if (item.repeat) {
                    if (expression(file, *item.repeat, fixedType(result.table.primitive("usize"))) == error) return error;
                    const auto value = record(file, *item.repeat).constantBits;
                    if (!value && validatingDefault() && pendingConstant(file, *item.repeat)) return deferred;
                    if (!value) return fail(item.at.source, "type.repeat-count", "A repetition count must be compile-time known.");
                    if (!*value) return fail(item.at.source, "type.repeat-count", "A repetition count must be positive.");
                    count = *value;
                }
                if (count > UINT64_MAX - explicitCount) return fail(item.at.source, "type.repeat-count", "The element count does not fit in `usize`.");
                counts.push_back(count);
                explicitCount += count;
            }
            std::uint64_t position = 0;
            bool expanded = false, bad = false;
            bool known = !members || (members->completeBody && members->destructors.empty());
            std::vector<ID> fields(members ? members->fields.size() : 0, deferred);
            ConstantElements elements;
            ID spreadValue = deferred;
            for (std::size_t i = 0; i < initializers.size(); ++i) {
                const auto& [item, frame] = initializers[i];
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
                if (item.value && inExpansion(frame, [&] { return expression(file, *item.value, {element, pattern}); }) == error) bad = true;
                ID shorthandValue = deferred;
                if (!item.value && item.field && !item.useDefault) {
                    const auto offset = item.field->at.source.begin;
                    const auto& resolvedNames = names.at(file);
                    const auto use = resolvedNames.shorthandFields.find(offset);
                    if (use != resolvedNames.shorthandFields.end()) {
                        const auto& entry = resolvedNames.uses[use->second];
                        const auto actual = result.table.valueType(resolved(&entry, false, element));
                        const auto target = result.table.valueType(element);
                        if (actual == error) bad = true;
                        else if (!result.table.accepts(target, actual, false)) {
                            mismatch(entry.range, target, actual);
                            bad = true;
                        } else {
                            record(file, id).shorthands.emplace_back(offset, TypedShorthand{use->second, actual, implicitConversions(actual, target)});
                            if (known && !bad) shorthandValue = convertConstant(bindingValue(entry), target);
                        }
                    }
                }
                if (known && !bad && !item.useDefault) {
                    const auto value = item.value ? inExpansion(frame, [&] { return knownValue(file, *item.value, element); }) : shorthandValue;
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
                    return fail(initializerSite(at, init), "type.missing-field", "The required field " + diagnosticCode(interner.text(binding.name->symbol)) + " has no initializer.");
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

        static inline bool comparableCallable(const SemanticType& shape) {
            return shape.form == TypeForm::Function || (shape.form == TypeForm::Closure && shape.captures.empty());
        }

        inline ID equalityType(ID value, std::set<ID>& visiting, bool builtinOnly = false) {
            const auto boolean = result.table.primitive("bool");
            value = result.table.valueType(value);
            const auto& shape = result.table[value];
            if (
                TypeTable::width(shape.name)
                || shape.name == "bool"
                || shape.form == TypeForm::Pointer
                || shape.form == TypeForm::Nullable
                || comparableCallable(shape)
            ) return boolean;
            if (shape.form == TypeForm::Array) {
                const auto& element = result.table[shape.parts.front()];
                return TypeTable::width(element.name) || element.name == "bool" ? boolean : error;
            }
            if (value == deferred || shape.form == TypeForm::Parameter) return deferred;
            if (!builtinOnly && (ownOperator(value, "==", 2, 0) || mayHaveTraitMembers(value))) return deferred;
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
            const auto& syntax = ast(file).exprs[expr.index].syntax;
            if (std::holds_alternative<TypeOperandExpr>(syntax)) return true;
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) return namesType(file, group->expression);
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax); postfix && interner.text(postfix->operation) == "!")
                return namesType(file, postfix->operand);
            if (const auto* call = std::get_if<CallExpr>(&syntax)) return namesType(file, call->callee);
            if (const auto* index = std::get_if<IndexExpr>(&syntax); index && !index->slice) return namesType(file, index->operand);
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
                    || item == "tag_of"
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
                    || namesTypePack(*target)
                    || target->target.kind == "reflection"
                    || (target->target.status == NameStatus::Builtin && target->name && detail::isPrimitiveTypeName(interner.text(*target->name)))
                );
        }
        inline void foldComparison(FileID file, ExprID id, ExprID lhs, ExprID rhs, ID common, std::string_view op) {
            const auto& left = record(file, lhs);
            const auto& right = record(file, rhs);
            if (!left.constantBits || !right.constantBits) {
                record(file, id).unevaluatedConstant = constantNumber(left) && constantNumber(right);
                return;
            }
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

        inline std::optional<ID> builtinComparison(FileID file, ExprID id, const ExprID* left, ID a,
            const ExprID* right, ID b, std::string_view op) {
            if (a == deferred || b == deferred) return {};
            const auto boolean = result.table.primitive("bool");
            const bool equality = op == "==" || op == "!=";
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
                if (comparableCallable(x)) return boolean;
                if (const auto* members = membersOf(a); members && members->enumeration) {
                    if (enumTag(*members) != result.table.primitive("void")) {
                        std::set<ID> visiting;
                        if (equalityType(a, visiting, true) == boolean) return boolean;
                    }
                }
            }
            if (equality && (x.form == TypeForm::Pointer || x.form == TypeForm::Nullable || y.form == TypeForm::Pointer || y.form == TypeForm::Nullable)) {
                if (result.table.accepts(a, b, false)) { finish(file, *right, b, a, false); return boolean; }
                if (result.table.accepts(b, a, false)) { finish(file, *left, a, b, false); return boolean; }
            }
            return {};
        }

        // Speculative expression checks can evaluate defaults, constraints and
        // declaration conditions. Keep diagnostics and instances local to the trial.
        template <typename Apply>
        inline auto checkingTrial(Apply apply) -> decltype(apply(std::declval<TypeChecker&>())) {
            TypeChecker trial = *this;
            trial.result.diagnostics.clear();
            std::deque<FunctionInstance> frames;
            std::deque<Scope> scopes;
            std::map<FunctionInstance*, FunctionInstance*> remapped;
            const auto copyFrame = [&](FunctionInstance* original, std::size_t instance) -> FunctionInstance* {
                if (!original) return nullptr;
                auto [found, fresh] = remapped.try_emplace(original);
                if (fresh)
                    found->second = instance < result.instances.size() && original == &result.instances[instance]
                        ? &trial.result.instances[instance] : &frames.emplace_back(*original);
                return found->second;
            };
            trial.current = copyFrame(current, currentID);
            for (auto& caller : trial.constantCallers) {
                caller.instance = copyFrame(caller.instance, caller.id);
                caller.bindings = &scopes.emplace_back(*caller.bindings);
            }
            trial.expansionOwner = copyFrame(expansionOwner, result.instances.size());
            std::optional<DefaultEvaluation> evaluating;
            if (evaluatingDefault) trial.evaluatingDefault = &evaluating.emplace(*evaluatingDefault);
            return apply(trial);
        }

        inline std::optional<ID> comparisonOperator(FileID file, ExprID id, std::string_view op, ExprID left, std::optional<ID> a,
            ExprID right, std::optional<ID> b, bool equalityPart) {
            const auto at = ast(file).exprs[id.index].source;
            const auto reversed = op == "<" ? ">" : op == ">" ? "<" : "==";
            struct Choice {
                OperatorMatch match;
                ID owner;
                ID actual;
                ExprID self;
                ExprID operand;
                bool right;
            };
            const auto tryMatch = [&](TypeChecker& checker, Choice& choice, ComparisonProbe* probe) {
                auto& [match, owner, actual, self, operand, onRight] = choice;
                if (owner == deferred) {
                    owner = checker.expression(file, self);
                    if (owner.index <= inferred.index) return owner;
                    match = checker.lookupOperator(at, owner, onRight ? reversed : op, 2, 0, {}, deferred, false);
                    if (match.ambiguous)
                        return checker.fail(at, "type.ambiguous-operator", "More than one visible trait supplies this comparison on an operand.");
                    if (!match.ref) return deferred;
                }
                ArgumentFailure failure;
                const auto signature = checker.selectOperator(file, id, match, owner, 0, operand, actual, &failure, nullptr, deferred, probe);
                if (failure.parameter) return checker.argumentFailure(at, failure);
                if (signature.index <= inferred.index) return signature;
                const auto& parts = checker.result.table[signature].parts;
                if (parts.size() != 3 || !checker.result.table.accepts(parts[2], actual, true)) return deferred;
                if (!checker.operatorDecl(*match.ref).comptimeParameters)
                    return actual == deferred
                        ? checker.expression(file, operand, fixedType(parts[2]), true)
                        : actual;
                return checker.record(file, operand).type;
            };

            std::vector<Choice> candidates;
            for (const bool onRight : {false, true}) {
                const auto owner = onRight ? b : a;
                const auto self = onRight ? right : left;
                const auto other = onRight ? a : b;
                const auto actual = other.value_or(deferred);
                const auto operand = onRight ? left : right;
                OperatorMatch match{};
                if (owner) {
                    match = lookupOperator(at, *owner, onRight ? reversed : op, 2, 0, {}, deferred, false);
                    if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this comparison on an operand.");
                    if (!match.ref) continue;
                }
                else if (argumentKind(file, self) == ArgumentKind::Contextual) continue;
                // The same declaration, receiver and argument types deduce
                // the same compile-time arguments.
                if (match.ref && !candidates.empty() && candidates.front().match.ref == match.ref && candidates.front().owner == owner
                    && actual != deferred && candidates.front().actual == actual) continue;
                candidates.push_back({match, owner.value_or(deferred), actual, self, operand, onRight});
            }
            if (candidates.empty()) return {};

            const auto apply = [&](Choice& candidate) -> std::optional<ID> {
                const auto prior = record(file, candidate.operand);
                const auto actual = tryMatch(*this, candidate, nullptr);
                if (candidate.actual != deferred) record(file, candidate.operand) = prior;
                if (actual == error) return error;
                if (actual.index <= inferred.index) return {};
                auto& checked = record(file, id);
                if (equalityPart) {
                    checked.equalityOperator = candidate.match.ref;
                    checked.equalityInstance = candidate.match.instance;
                    checked.equalityReversed = candidate.right;
                }
                else {
                    checked.target = candidate.match.ref;
                    checked.instance = candidate.match.instance;
                    checked.comparisonReversed = candidate.right;
                }
                return result.table.primitive("bool");
            };
            // With no competing candidate there is no other deduction to
            // protect. Preserve the ordinary call diagnostics on this path.
            if (candidates.size() == 1 && candidates.front().match.ref) return apply(candidates.front());

            Choice* selected = nullptr;
            std::optional<DeclarationRef> selectedSource;
            std::string selectedOwner;
            std::vector<Diagnostic> rejected;
            for (auto& candidate : candidates) {
                const auto& [match, owner, actual, self, operand, onRight] = candidate;
                auto source = match.ref;
                auto ownerName = result.table.spelling(owner);
                const auto sig = match.ref && !match.trait && !operatorDecl(*match.ref).comptimeParameters
                    && !operatorDecl(*match.ref).condition ? knownOperatorSignature(*match.ref, owner) : deferred;
                bool applies = false;
                if (sig.index > inferred.index && actual != deferred) {
                    applies = result.table.accepts(result.table[sig].parts[2], actual, true);
                }
                else {
                    ComparisonProbe probe;
                    auto [matched, target, targetOwner, ambiguous, issues] = checkingTrial([&](TypeChecker& trial) {
                        auto attempt = candidate;
                        const auto result = tryMatch(trial, attempt, &probe);
                        return std::tuple{result.index > inferred.index, attempt.match.ref, trial.result.table.spelling(attempt.owner),
                            attempt.match.ambiguous, std::move(trial.result.diagnostics)};
                    });
                    if (probe.invalidCondition || ambiguous) {
                        for (auto& diagnostic : issues) fail(std::move(diagnostic));
                        return error;
                    }
                    applies = matched && std::ranges::none_of(issues, [](const auto& diagnostic) {
                        return diagnostic.severity == DiagnosticSeverity::Error;
                    });
                    source = target;
                    ownerName = std::move(targetOwner);
                    if (!applies && target && rejected.empty()) rejected = std::move(issues);
                }
                if (!applies) continue;
                if (selected)
                    return fail(at, "type.ambiguous-operator", "Both operands supply an applicable comparison operator.", {}, {
                        {operatorDecl(*selectedSource).operation.at.source, "Candidate on " + selectedOwner, true},
                        {operatorDecl(*source).operation.at.source, "Candidate on " + ownerName, true}
                    });
                selected = &candidate;
                selectedSource = source;
                selectedOwner = std::move(ownerName);
            }
            if (!selected) {
                if (rejected.empty()) return {};
                for (auto& diagnostic : rejected) fail(std::move(diagnostic));
                return error;
            }
            return apply(*selected);
        }

        inline ID comparison(FileID file, ExprID id, const ComparisonExpr& test) {
            const auto boolean = result.table.primitive("bool");
            auto& checked = record(file, id);
            checked.target.reset();
            checked.instance.reset();
            checked.equalityOperator.reset();
            checked.equalityInstance.reset();
            checked.equalityConversion.reset();
            checked.comparisonReversed = false;
            checked.equalityReversed = false;
            checked.builtin = {};
            const auto* left = std::get_if<ExprID>(&test.left);
            const auto* right = std::get_if<ExprID>(&test.right);
            const auto typeComparison = [&] {
                const auto a = aliasOperand(file, test.left), b = aliasOperand(file, test.right);
                checked.builtin = "type-comparison";
                if (a == error || b == error) return error;
                if ((concreteType(a) || genericDeclaration(a)) && (concreteType(b) || genericDeclaration(b)))
                    checked.constantBits = (a == b) == (interner.text(test.operation) == "==");
                return boolean;
            };
            if (!left || !right) return typeComparison();
            if (namesType(file, *left) || namesType(file, *right)) return typeComparison();
            const auto op = interner.text(test.operation);
            auto constants = literals(file);
            if (constants.matches(*left) && constants.matches(*right)) return constants.compare(id, *left, *right, op);
            const auto at = ast(file).exprs[id.index].source;
            const OperatorOperandScope reuse{*this, at};
            const auto a = probeOperand(file, *left);
            const auto b = probeOperand(file, *right);
            if (a == error || b == error) return error;
            const auto traitObject = [&](std::optional<ID> type) {
                return type && result.table[*type].form == TypeForm::TraitImplementation;
            };
            if (traitObject(a) || traitObject(b))
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            const auto leftKind = argumentKind(file, *left), rightKind = argumentKind(file, *right);
            const bool simpleLeft = leftKind == ArgumentKind::Contextual, simpleRight = rightKind == ArgumentKind::Contextual;
            const auto needsType = [&](ExprID operand) { return requiresOperandType(file, operand) || constants.matches(operand); };
            const auto natural = [&](TypeChecker& checker, bool fallback) {
                const auto independently = [&](ExprID operand, std::optional<ID> type, bool simple) {
                    return type ? *type : simple ? deferred : checker.expression(file, operand);
                };
                auto x = independently(*left, a, simpleLeft), y = independently(*right, b, simpleRight);
                // The built-in contexts apply to the operand itself. They don't
                // propagate a type into the branches of if or match.
                const auto builtinContext = [&](ID other, ExprID operand) {
                    if (other.index <= inferred.index) return false;
                    const auto& type = checker.result.table[other];
                    auto numbers = checker.literals(file);
                    if (numbers.matches(operand)) return TypeTable::width(type.name) && numbers.fits(operand, other);
                    if (op != "==" && op != "!=") return false;
                    const auto& syntax = ast(file).exprs[ungroup(file, operand).index].syntax;
                    if (const auto* literal = std::get_if<LiteralExpr>(&syntax); literal && interner.text(literal->spelling) == "void")
                        return type.form == TypeForm::Nullable;
                    if (const auto* members = checker.membersOf(other))
                        return members->enumeration && checker.enumTag(*members) != checker.result.table.primitive("void");
                    return false;
                };
                if (x == error || y == error) return std::pair{x, y};
                if (!a && simpleLeft && (fallback || builtinContext(y, *left))) x = checker.expression(file, *left, fixedType(y));
                if (!b && simpleRight && (fallback || builtinContext(x, *right))) y = checker.expression(file, *right, fixedType(x));
                return std::pair{x, y};
            };
            const auto primary = op == "!=" ? std::string_view{"=="} : op == "<=" || op == ">=" ? op.substr(0, 1) : op;
            if (a && b) {
                if (auto builtin = builtinComparison(file, id, left, *a, right, *b, op)) return *builtin;
            }
            else if ((!a || builtinOperator(*a, primary, 2)) && (!b || builtinOperator(*b, primary, 2))) {
                const bool builtinApplies = checkingTrial([&](TypeChecker& trial) {
                    const auto [x, y] = natural(trial, false);
                    return x != error && y != error && trial.builtinComparison(file, id, left, x, right, y, op).has_value()
                        && std::ranges::none_of(trial.result.diagnostics,
                            [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; });
                });
                if (builtinApplies) {
                    const auto [x, y] = natural(*this, false);
                    if (auto builtin = builtinComparison(file, id, left, x, right, y, op)) return *builtin;
                }
            }

            if (auto value = comparisonOperator(file, id, primary, *left, a, *right, b, false)) {
                if (*value == error || primary == op || op == "!=") return *value;
                const auto x = record(file, *left).type, y = record(file, *right).type;
                std::set<ID> visiting;
                if (x == y && equalityType(x, visiting, true) == boolean) {
                    record(file, id).builtin = "inclusive-comparison";
                    return boolean;
                }
                // Test built-in equality on the types selected by the strict
                // comparison. Any conversions belong only to the equality arm.
                if (auto conversion = x != y && builtinOperator(x, "==", 2) && builtinOperator(y, "==", 2)
                        ? checkingTrial([&](TypeChecker& trial) -> std::optional<ComparisonConversion> {
                    auto& l = trial.record(file, *left).conversions;
                    auto& r = trial.record(file, *right).conversions;
                    l.clear();
                    r.clear();
                    if (!trial.builtinComparison(file, id, left, x, right, y, "==")) return {};
                    if (!l.empty()) return ComparisonConversion{false, std::move(l)};
                    return ComparisonConversion{true, std::move(r)};
                }) : std::nullopt) {
                    auto& typed = record(file, id);
                    typed.builtin = "inclusive-comparison";
                    if (!conversion->steps.empty()) typed.equalityConversion = std::move(conversion);
                    return boolean;
                }
                if (auto equal = comparisonOperator(file, id, "==", *left, x, *right, y, true)) return *equal;
                return fail(at, "type.comparison", "An inclusive comparison also requires equality for these operands.");
            }
            const auto pending = [&](std::optional<ID> value) {
                return value && (*value == deferred || result.table[*value].form == TypeForm::Parameter);
            };
            if (pending(a) || pending(b)) return deferred;
            const auto unsupported = [&] { return fail(at, "type.comparison", "These operands do not support this comparison."); };
            if (!a && !b && simpleLeft && simpleRight && needsType(*left) && needsType(*right))
                return unsupported();
            const auto [x, y] = natural(*this, true);
            if (x == error || y == error) return error;
            if (auto builtin = builtinComparison(file, id, left, x, right, y, op)) return *builtin;
            if (x == deferred || y == deferred || result.table[x].form == TypeForm::Parameter || result.table[y].form == TypeForm::Parameter)
                return deferred;
            if ((op == "==" || op == "!=") && x == y) {
                if (const auto* members = membersOf(x); members && members->enumeration) {
                    if (enumTag(*members) == result.table.primitive("void"))
                        return fail(at, "type.untagged-equality", "An untagged enum has no equality operator.");
                    std::set<ID> visiting;
                    const auto supports = equalityType(x, visiting, true);
                    return supports == error ? fail(at, "type.comparison", "Each enum payload must support equality.") : supports;
                }
            }
            return unsupported();
        }

        inline ID iteratorStep(SourceRange at, ID yielded, ID returned) {
            const auto* module = &index.graph.modules.front();
            for (auto name : {"std", "iterator"}) {
                const auto symbol = interner.find(name);
                if (!symbol) { module = nullptr; break; }
                const auto child = module->children.find(*symbol);
                if (child == module->children.end()) { module = nullptr; break; }
                module = &index.graph.modules[child->second.index];
            }
            const auto name = interner.find("Step");
            if (!module || !name)
                return fail(at, "type.iterator-step-missing", "Resuming this iterator requires std:iterator:Step.");
            const auto binding = module->lookupPathStep(*name, false, true);
            const auto* item = std::get_if<ModuleBinding>(&binding);
            const auto* ref = item ? std::get_if<DeclarationRef>(item) : nullptr;
            if (!ref)
                return fail(at, "type.iterator-step-missing", "Resuming this iterator requires std:iterator:Step.");
            const auto malformed = [&] {
                return fail(at, "type.iterator-step-shape", "std:iterator:Step must declare type parameters and the variants Yielded(Y) and Returned(R), in that order, with Returned as a failure variant.");
            };
            const auto* decl = std::get_if<EnumDecl>(&syntaxOf(*ref));
            if (!decl || !decl->name || !decl->parameters || decl->parameters->items.size() != 2 || decl->condition) return malformed();
            const auto& params = *decl->parameters;
            for (const auto& param : params.items)
                if (!param.category || interner.text(*param.category) != "type" || param.pack || param.constraint) return malformed();
            const auto* members = membersOf(nominal(*ref, *decl->name));
            if (!members || !members->completeBody || enumTag(*members) == result.table.primitive("void")) return malformed();
            const Site key{ref->file, ref->declaration.index};
            collectParameters(key, params, typeParameters);
            const auto generic = typeParameters.find(key);
            if (generic == typeParameters.end() || generic->second.parameters.size() != 2) return malformed();
            const auto& variants = decl->body.variants;
            if (variants.size() != 3 || !std::holds_alternative<FailureSection>(variants[1])) return malformed();
            for (std::size_t i = 0; i < 2; ++i) {
                const auto* variant = std::get_if<Variant>(&variants[i * 2]);
                if (!variant || !variant->name || !variant->payload
                    || interner.text(variant->name->symbol) != (i == 0 ? "Yielded" : "Returned")
                    || type(ref->file, *variant->payload) != generic->second.parameters[i]) return malformed();
            }
            auto shape = result.table[nominal(*ref, *decl->name)];
            shape.parts = {yielded, returned};
            const auto id = internType(std::move(shape), at);
            instantiationSites.try_emplace(id, at);
            return permittedType(id, at) ? id : error;
        }

        inline ID iterationSignature(FileID file, ExprID operand, OperatorMatch& match, ID owner) {
            const auto& op = operatorDecl(*match.ref);
            if (!checkingDefinitions || concreteType(owner) || result.table[owner].form == TypeForm::TraitSelf)
                return selectOperator(file, operand, match, owner, 0);
            if (match.trait || op.condition || op.comptimeParameters || !op.result) return deferred;
            return specializeType(owner, memberSignature(*match.ref, *op.result, op.parameters, owner));
        }

        inline ID iteratorType(FileID file, ExprID operand, ID source, bool mutableItem, ID expected = deferred) {
            const auto& shape = result.table[source];
            if (shape.form == TypeForm::Iterator || source == error || source == deferred || shape.name == "^") return source;
            const auto at = ast(file).exprs[operand.index].source;
            if (shape.form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an iteration operand.");
            const auto* post = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, operand).index].syntax);
            const bool grant = post && interner.text(post->operation) == "!";
            const bool mutableTemporary = mutableItem && category(file, operand) == ValueCategory::Prvalue;
            if (shape.form == TypeForm::Slice && grant)
                return fail(at, "type.iterable", "A slice has no mutable iteration operator.");
            if (shape.form != TypeForm::Range && shape.form != TypeForm::InclusiveRange && shape.form != TypeForm::Array && shape.form != TypeForm::Slice) {
                auto match = lookupOperator(at, source, grant || mutableTemporary ? "in!" : "in", 1, 0);
                if (mutableTemporary && !grant && !match.ambiguous) {
                    const auto fits = match.ref && (expected.index <= inferred.index || checkingTrial([&](TypeChecker& trial) {
                        auto candidate = match;
                        const auto signature = trial.iterationSignature(file, operand, candidate, source);
                        const auto& sig = trial.result.table[signature];
                        return !sig.parts.empty() && trial.result.table.accepts(expected, sig.parts.front(), false);
                    }));
                    if (!fits) match = lookupOperator(at, source, "in", 1, 0);
                }
                if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this iteration operator.");
                if (match.ref && operatorDecl(*match.ref).result) {
                    const auto signature = iterationSignature(file, operand, match, source);
                    auto& checked = record(file, operand);
                    checked.iterationOperator = match.ref;
                    checked.iterationInstance = match.instance;
                    if (signature.index <= inferred.index) return signature;
                    return result.table[signature].parts.front();
                }
                if (shape.form == TypeForm::Parameter) return deferred;
                if (const auto* members = membersOf(source); members && !members->completeBody) return deferred;
                return fail(at, "type.iterable", grant ? "This value does not provide a mutable iteration operator." : "This value does not provide an iteration operator.");
            }
            auto element = shape.parts.front();
            if (shape.form != TypeForm::Slice && (grant || mutableTemporary))
                element = result.table.wrap(TypeForm::Mutable, element);
            const auto pointer = result.table.wrap(TypeForm::Pointer, element);
            return result.table.intern({TypeForm::Iterator, {}, {pointer, result.table.primitive("void")}});
        }

        inline ID iterationElement(ID iter, bool view) const {
            if (result.table[iter].form != TypeForm::Iterator) return error;
            const auto yielded = result.table[iter].parts.front();
            if (!view) return yielded;
            const auto& pointer = result.table[yielded];
            return pointer.form == TypeForm::Pointer ? pointer.parts.front() : error;
        }

        inline void loopBinding(FileID file, StmtID id, const IteratorFor& head, ID source, ID iter, ID binding, bool mut) {
            auto& checked = statementRecord(file, id);
            checked.iterator = iter;
            const bool view = result.table[source].form != TypeForm::Iterator;
            checked.iterationView = view;
            if (!head.name) return;
            if (iter == error || iter == deferred || result.table[iter].name == "^") {
                bind(head.name, fixedType(iter == error ? error : deferred));
                return;
            }
            const auto element = iterationElement(iter, view);
            const auto actual = result.table.valueType(element);
            const auto want = result.table.valueType(binding);
            auto pattern = expressionPattern(file, head.iterable);
            if (const auto op = record(file, head.iterable).iterationOperator) {
                if (const auto& returns = operatorDecl(*op).result) pattern = specializeType(pattern, type(op->file, *returns));
            }
            if (view && result.table[pattern].form != TypeForm::Iterator) {
                if (result.table[pattern].form == TypeForm::Range || result.table[pattern].form == TypeForm::InclusiveRange
                    || result.table[pattern].form == TypeForm::Array || result.table[pattern].form == TypeForm::Slice)
                    pattern = result.table[pattern].parts.front();
                else pattern = actual;
            } else if (result.table[pattern].form == TypeForm::Iterator) {
                pattern = iterationElement(pattern, view);
            } else pattern = actual;
            pattern = result.table.valueType(pattern);
            const auto badBinding = [&](std::string_view code, std::string_view message) {
                fail(head.at.source, std::string(code), std::string(message));
                bind(head.name, fixedType(error));
            };
            if (element == error) {
                bind(head.name, fixedType(error));
                return;
            }
            if (head.type && result.table[want].name == "void"
                && !dependsOnParameter(ast(file).types[head.type->index].source)) {
                badBinding("type.iteration-type", "A loop binding cannot be declared with the type void.");
                return;
            }
            if (result.table[actual].name == "void" && result.table[pattern].name == "void") {
                badBinding("type.iteration-type", "This iterator produces no value to bind. Use for void in iterable.");
                return;
            }
            if (view && mut && result.table[element].form != TypeForm::Mutable) {
                badBinding("own.loop-grant", "The iterable must grant access to mutable elements.");
                return;
            }
            if (!result.table.accepts(want, actual, view)) {
                badBinding("type.iteration-type", view ? "The loop binding must match the element type."
                    : "The yielded value does not convert to the declared loop binding type.");
                return;
            }
            const bool inferredBinding = want == inferred || want == deferred;
            if (!inferredBinding) {
                checked.itemConversions = implicitConversions(actual, want);
                pattern = writtenPattern(file, *head.type, binding);
            }
            bind(head.name, bindingType({inferredBinding ? actual : want, pattern}, mut));
        }

        inline ID functionValue(FileID file, ExprID id, ID type, ExpressionUse context) {
            auto& checked = record(file, id);
            if (!checked.target || result.table[type].form != TypeForm::Closure || !checked.receiver.empty()) return type;
            const auto target = *checked.target;
            const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(target));
            if (!fn && !std::holds_alternative<OperatorDecl>(syntaxOf(target))) return type;
            if (fn && fn->contracts && context != ExpressionUse::Callee)
                return fail(ast(file).exprs[id.index].source, "own.contract-callable", "A function with a partial `void` contract must be called directly.");
            SemanticType value{TypeForm::ValueArgument, {}, {type}};
            value.function = ConstantFunction{target.file, target.declaration.index, false, checked.instance};
            const auto* op = std::get_if<OperatorDecl>(&syntaxOf(target));
            const auto name = fn && fn->name ? std::string(interner.text(fn->name->symbol))
                : op && op->operation.spelling ? FunctionInstance::operatorSpelling(interner.text(*op->operation.spelling)) : "op";
            auto& display = result.table.constantFunctions.try_emplace(*value.function, TypeTable::FunctionSpelling{name}).first->second;
            if (checked.instance) {
                const auto& instance = result.instances[*checked.instance];
                display.owner = instance.owner;
                const auto* params = fn && fn->comptimeParameters ? &*fn->comptimeParameters : op && op->comptimeParameters ? &*op->comptimeParameters : nullptr;
                if (params) display.arguments.emplace(instance.arguments.end() - params->items.size(), instance.arguments.end());
            }
            checked.constantValue = result.table.intern(std::move(value));
            return type;
        }

        inline ID valueFold(FileID file, ExprID id, const FoldExpr& fold, Expected expected, ExpressionUse context) {
            const auto at = ast(file).exprs[id.index].source;
            const auto before = result.diagnostics.size();
            const auto frames = expand(at);
            if (!frames) return result.diagnostics.size() == before ? deferred : error;
            const auto* operand = std::get_if<ExprID>(&fold.operand);
            if (!operand)
                return fail(at, "type.fold-kind", "A value fold requires a value pattern.");
            if (frames->empty()) {
                const auto site = current && current->callSite ? *current->callSite : at;
                return fail(site, "type.pack-fold", "A fold requires at least one pack element.", {},
                    site == at ? std::vector<DiagnosticRelated>{} : std::vector<DiagnosticRelated>{{at, "Empty fold pattern"}});
            }
            auto& paths = record(file, id).foldPatterns;
            paths.clear();
            for (const auto& frame : *frames) paths.push_back(frame.path);
            TypedExpression last;
            ID combined = deferred;
            if (frames->size() == 1) {
                combined = inExpansion(frames->front(), [&] {
                    const auto value = expression(file, *operand, expected, false, context);
                    last = record(file, *operand);
                    record(file, *operand).conversions.clear();
                    return value;
                });
            } else {
                const auto op = interner.text(fold.operation);
                for (std::size_t i = 1; i < frames->size(); ++i) {
                    combined = inExpansion((*frames)[i], [&] {
                        auto& step = record(file, id);
                        step = {};
                        const auto left = i == 1 ? *operand : id;
                        const auto value = binaryType(file, id, left, *operand, op,
                            i == 1 ? std::nullopt : std::optional{combined}, &(*frames)[i - 1]);
                        step.type = value;
                        last = step;
                        return value;
                    });
                    if (combined == error || combined == deferred) return combined;
                }
            }
            auto& checked = record(file, id);
            checked.constantBits = last.constantBits;
            checked.constantValue = last.constantValue;
            checked.unevaluatedConstant = last.unevaluatedConstant;
            return combined;
        }

        inline ID combinationFold(FileID file, ExprID id, const FoldExpr& fold) {
            const auto at = ast(file).exprs[id.index].source;
            const auto before = result.diagnostics.size();
            const auto frames = expand(at);
            if (!frames) return result.diagnostics.size() == before ? deferred : error;
            if (frames->empty())
                return fail(at, "type.pack-fold", "A fold requires at least one pack element.");
            const auto op = interner.text(fold.operation);
            if (op != "|" && op != "&") return fail(at, "type.fold-kind", "A trait fold uses `|` or `&`.");
            ID combined = deferred;
            bool first = true;
            for (const auto& frame : *frames) {
                const auto element = inExpansion(frame, [&] { return typeArgument(file, fold.operand); });
                if (element == error || element == deferred) return element;
                combined = first ? element : combination(op, combined, element);
                first = false;
            }
            return combined;
        }

        inline ID infer(FileID file, ExprID id, Expected targetType, ExpressionUse context) {
            const auto expected = targetType.type;
            const auto& node = ast(file).exprs[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorExpr>(syntax)) return error;
            if (targetType.operandProbe && !std::holds_alternative<GroupExpr>(syntax)) {
                const auto kind = argumentKind(file, id);
                if (kind == ArgumentKind::Contextual || kind == ArgumentKind::Quoted) {
                    operandNeedsContext = true;
                    return deferred;
                }
            }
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
                    if ((expected == deferred && (targetType.allowUntyped || evaluatingDefault))
                        || result.table[expected].form == TypeForm::Parameter) return deferred;
                    return fail(node.source, "type.null-context", "The `null` value requires a nullable pointer or closure type.");
                }
                if (token == "true" || token == "false") record(file, id).constantBits = token == "true";
                return resolved(use(file, id), false, expected);
            }
            if (const auto* query = std::get_if<TraitQueryExpr>(&syntax)) return traitQuery(file, id, *query, context);
            if (constants.matches(id)) return constants.number(id, expected);
            if (std::holds_alternative<FormatExpr>(syntax))
                return fail(node.source, "type.formatted-argument", "A formatted string can only be a positional argument of a call.");
            if (const auto* path = std::get_if<PathExpr>(&syntax)) {
                const auto* base = operandName(file, path->base);
                if (base && base->target.kind == "pack" && !base->expansion) return packLength(file, path->base, path->segment, &record(file, id));
            }
            if (std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<PathExpr>(syntax)) {
                if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.operation) {
                    if (path->segment.operation->conversion)
                        return fail(path->segment.operation->at.source, "type.conversion-path", "A conversion operator cannot be named in a path.", "Use `as` to call a conversion operator.");
                    return functionValue(file, id, operatorValue(file, id, *path, expected), context);
                }
                if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                    const auto item = interner.text(path->segment.name->symbol);
                    const auto* name = use(file, id);
                    if (name && name->target.kind == "type-dependent" && (item == "inf" || item == "nan" || item == "fromBits" || item == "toBits")) {
                        const auto owner = pathOwner(file, id, *path);
                        if (floatingType(owner)) {
                            if (path->segment.arguments) return fail(node.source, "type.argument-count", "This member takes no compile-time arguments.");
                            auto& checked = record(file, id);
                            checked.builtin = item;
                            if (item == "inf" || item == "nan") {
                                const bool single = result.table[owner].name == "f32";
                                checked.constantBits = item == "inf" ? (single ? 0x7f800000ull : 0x7ff0000000000000ull)
                                    : (single ? 0x7fc00000ull : 0x7ff8000000000000ull);
                                return owner;
                            }
                            const auto bits = floatBitsType(owner);
                            const bool fromBits = item == "fromBits";
                            const auto signature = callableType({TypeForm::Closure, {}, fromBits ? std::vector<ID>{owner, bits} : std::vector<ID>{bits, owner}, {false}});
                            if (context != ExpressionUse::Callee) {
                                using Builtin = ConstantFunction::Builtin;
                                const bool single = result.table[owner].name == "f32";
                                const auto builtin = fromBits ? (single ? Builtin::F32FromBits : Builtin::F64FromBits)
                                    : (single ? Builtin::F32ToBits : Builtin::F64ToBits);
                                SemanticType value{TypeForm::ValueArgument, {}, {signature}};
                                value.function = ConstantFunction{{}, {}, false, {}, builtin};
                                checked.constantValue = result.table.intern(std::move(value));
                            }
                            return signature;
                        }
                    }
                    const auto* pack = operandName(file, path->base);
                    if (pack && pack->target.kind == "reflection-pack" && pack->expansion) {
                        const auto selected = selectedPackElement(*pack);
                        if (!selected) return deferred;
                        const auto* fields = expandedFieldPack(file, *pack);
                        if (!fields || *selected >= fields->fields.size()) return deferred;
                        const auto field = fields->fields[*selected];
                        if (item == "name") {
                            const auto& declaration = std::get<FieldDecl>(syntaxOf(field));
                            const auto& name = declaration.fields[field.declarator].name;
                            if (!name) return deferred;
                            const auto spelling = "\"" + std::string(interner.text(name->symbol)) + "\"";
                            return LiteralTyper{result.table, result.diagnostics, node.source, record(file, id)}
                                .quoted(spelling, false, expected);
                        }
                        if (item == "index") {
                            record(file, id).constantBits = *selected;
                            return result.table.primitive("usize");
                        }
                        return fail(path->segment.name->at.source, "type.field-reflection", "This field reflection item is unavailable.");
                    }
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
                            const auto subject = reflectionType(file, *base);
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
                                if (shape.form != TypeForm::Array) return fail(node.source, "type.array-reflection", "`len` requires an array type.");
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
                    if (genericDeclaration(target))
                        return fail(node.source, "own.dup-type", "Use a concrete instantiation for this `dup` query.");
                    if (target == deferred) {
                        if (const auto* e = std::get_if<ExprID>(&query->first)) {
                            const auto* ref = identity(use(file, *e));
                            if (ref && typeParameters.contains({ref->file, ref->declaration.index}) && !typeArguments(file, *e))
                                return fail(node.source, "own.dup-type", "Use a concrete instantiation for this `dup` query.");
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
                        const auto member = dependentMember(file, id, *path);
                        if (member == deferred && context != ExpressionUse::Callee) {
                            const auto& checked = record(file, id);
                            const auto ref = checked.target;
                            if (checked.traitOwner && checked.trait && checked.traitDeclaration) {
                                const auto declaration = *checked.traitDeclaration;
                                const auto& fn = std::get<FunctionDecl>(syntaxOf(declaration));
                                auto pattern = methodPattern(declaration);
                                if (!pattern) return deferred;
                                pattern->signature = traitSignature(declaration, *checked.traitOwner, *checked.trait, pattern->parameters);
                                return functionValue(file, id, genericValue(file, id, declaration, fn,
                                    comptimeParameters(fn), *pattern, expected), context);
                            }
                            const auto owner = pathOwner(file, id, *path);
                            if (ref && result.table[owner].form == TypeForm::Nominal && result.table[owner].declaration)
                                if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(*ref)); fn && (fn->comptimeParameters || runtimePacks(fn->parameters)))
                                    return functionValue(file, id, genericMember(file, id, nullptr, targetType, *ref, *fn,
                                        *result.table[owner].declaration, owner, DeductionMode::Final), context);
                        }
                        return functionValue(file, id, member, context);
                    }
                }
                if (const auto ref = parametricConstant(use(file, id))) return constantInstance(file, id, *ref);
                if (context != ExpressionUse::Callee) if (const auto* ref = identity(use(file, id))) {
                    const auto generic = generics.find({ref->file, ref->declaration.index});
                    const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(*ref));
                    if (fn && generic != generics.end()) {
                        if (const auto site = owners.find(generic->first); site != owners.end()) {
                            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                                const auto owner = pathOwner(file, id, *path);
                                if (const auto* members = membersOf(owner); members && !memberVisible(*members, path->segment.name->symbol, node.source))
                                    return fail(node.source, "type.private-field", "This member is private here.");
                                return functionValue(file, id, genericMember(file, id, nullptr, targetType, *ref, *fn,
                                    site->second, owner, DeductionMode::Final), context);
                            }
                        }
                        else return functionValue(file, id, genericValue(file, id, *ref, *fn, comptimeParameters(*fn), generic->second, expected), context);
                    }
                }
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
                    record(file, id).packElement = selectedPackElement(*entry);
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
                        return fail(
                            node.source, "type.c-variadic-value", "A variadic C function can only be called directly.",
                            {}, {{index.cImports.origins.at({ref->file, ref->declaration.index}), "C declaration"}}
                        );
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
                record(file, id).unevaluatedConstant = record(file, group->expression).unevaluatedConstant;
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
                        const bool mut = capture.type && writtenMutableType(file, *capture.type);
                        const auto binding = bindingType({deduced ? value : declared, original}, mut);
                        shape.captures.push_back(binding.type);
                        symbolic.captures.push_back(binding.pattern);
                        bind(capture.name, binding);
                    }
                    callable = result.table.intern(std::move(shape));
                    pattern = result.table.intern(std::move(symbolic));
                }
                if (current) local.expressionPatterns[patternSite(file, id.index)] = pattern;
                const auto& parts = result.table[callable].parts;
                const auto& patterns = result.table[pattern].parts;
                for (std::size_t i = 0; i < lambda->parameters.items.size(); ++i) {
                    const auto& param = lambda->parameters.items[i];
                    const Expected parameter{parts[i + 1], patterns[i + 1]};
                    bind(param.name, bindingType(parameter, mutableParameter(file, param)));
                    for (auto value : param.defaults) checkDefault(file, value, parameter);
                }
                const auto saved = std::exchange(wrapping, false);
                const auto* block = std::get_if<StmtID>(&lambda->body);
                const auto output = block ? generatorType(file, *block, {parts.front(), patterns.front()}, lambda->parameters)
                    : GeneratorType{{parts.front(), patterns.front()}, {}};
                const auto savedYield = std::exchange(yielding, output.yielded);
                const auto savedReturn = std::exchange(returnType, output.returned.type);
                auto savedControls = std::exchange(controls, {});
                const auto outerOperandExits = operandExits.size();
                const auto savedPattern = std::exchange(returnPattern, output.returned.pattern);
                auto* savedDefault = std::exchange(evaluatingDefault, nullptr);
                const auto outerReturn = std::exchange(mayReturn, false);
                const auto outerReachable = std::exchange(reachable, true);
                if (block) {
                    const auto at = ast(file).stmts[block->index].source;
                    const auto fallsThrough = statement(file, *block, returnType);
                    if (fallsThrough && returnType.index > inferred.index && result.table[returnType].name != "void" && !index.files.at(file)->hasError(at))
                        fail(closing(at), "type.return-path", "The end of this function is reachable without a return value.");
                } else expression(file, std::get<ExprID>(lambda->body), {returnType, returnPattern});
                yielding = savedYield;
                operandExits.resize(outerOperandExits);
                mayReturn = outerReturn;
                reachable = outerReachable;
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
                    TypeTable::FunctionSpelling display{};
                    for (const auto& parameter : lambda->parameters.items)
                        display.parameters.emplace_back(parameter.name ? interner.text(parameter.name->symbol) : std::string_view{});
                    result.table.constantFunctions.try_emplace(target, std::move(display));
                    record(file, id).constantValue = result.table.intern(std::move(function));
                }
                return callable;
            }
            if (const auto* iteration = std::get_if<IterationExpr>(&syntax)) {
                const auto& wanted = result.table[expected];
                const bool mutableItem = wanted.form == TypeForm::Iterator
                    && result.table[wanted.parts.front()].form == TypeForm::Pointer
                    && result.table[result.table[wanted.parts.front()].parts.front()].form == TypeForm::Mutable;
                return iteratorType(file, iteration->operand, expression(file, iteration->operand), mutableItem, expected);
            }
            if (const auto* folded = std::get_if<FoldExpr>(&syntax))
                return valueFold(file, id, *folded, targetType, context);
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
                const auto* base = operandName(file, subscript->operand);
                if (const auto pack = packBinding(base); result.table[pack].form == TypeForm::Pack) {
                    const auto index = packIndex(file, *subscript, pack);
                    if (!index) return error;
                    record(file, id).packElement = *index;
                    const auto element = result.table[pack].parts[*index];
                    if (result.table[element].form == TypeForm::ValueArgument) {
                        setConstant(file, id, element);
                        record(file, id).builtin = "comptime-value";
                        return result.table[element].parts.front();
                    }
                    record(file, subscript->operand).packElement = *index;
                    record(file, subscript->operand).type = result.table.valueType(element);
                    return result.table.valueType(element);
                }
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
                    if (checkingDefinitions && !subscript->slice && (index == deferred || form == TypeForm::Parameter)) return deferred;
                    const bool slice = subscript->slice || form == TypeForm::Range || form == TypeForm::InclusiveRange;
                    if (slice && targetType.operandProbe) {
                        const auto mutableSlice = lookupOperator(node.source, container, "[..]!", 2, 0);
                        if (mutableSlice.ref || mutableSlice.ambiguous) {
                            operandNeedsContext = true;
                            return deferred;
                        }
                    }
                    const auto& want = result.table[expected];
                    if (checkingDefinitions && slice && want.form == TypeForm::Parameter) return deferred;
                    const bool mut = slice ? want.form == TypeForm::Slice && result.table[want.parts.front()].form == TypeForm::Mutable : context == ExpressionUse::MutablePlace;
                    if (context != ExpressionUse::Projection && !projectionAccess(file, subscript->operand, mut)) return error;
                    const auto name = slice ? (mut ? "[..]!" : "[..]") : (mut ? "[]!" : "[]");
                    auto match = lookupOperator(node.source, container, name, 2, 0);
                    if (!match.ref && !slice && context == ExpressionUse::Projection)
                        match = lookupOperator(node.source, container, "[]!", 2, 0);
                    if (match.ambiguous) return fail(node.source, "type.ambiguous-operator", "More than one visible trait supplies this indexing operator.");
                    if (match.ref) {
                        const auto argument = slice ? result.table.wrap(TypeForm::Range, usize) : usize;
                        const auto sig = indexOperatorSignature(file, id, match, container, subscript->index, argument);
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
                                if (!len) return fail(node.source, "type.slice-length", "An open slice needs a `len()` method.");
                                MemberExpr length{subscript->operand, false, {SpelledName{{node.source}, *len}}};
                                const auto sig = memberType(file, id, container, length);
                                if (sig == error) return error;
                                if (checked.receiver != "self" || !checked.target || result.table[sig].parts != std::vector<ID>{usize, container})
                                    return fail(node.source, "type.slice-length", "An open slice needs `usize len(self)`.");
                                checked.sliceLength = checked.target;
                                checked.lengthInstance = checked.instance;
                                checked.instance.reset();
                                checked.receiver = {};
                            }
                        }
                        record(file, id).target = match.ref;
                        record(file, id).instance = match.instance;
                        record(file, id).provisionalIndex = checkingDefinitions && !slice && context == ExpressionUse::Projection;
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
                if (slice && shape.form == TypeForm::Array && targetType.operandProbe && mutableStorage(file, subscript->operand)) {
                    operandNeedsContext = true;
                    return deferred;
                }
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
                            return fail(node.source, "type.slice-range", "The exclusive upper bound would overflow `usize`.");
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
                const auto array = shape.form == TypeForm::Array ? record(file, subscript->operand).constantValue : std::nullopt;
                if (shape.length && value && *value >= *shape.length) {
                    if (!shortCircuited) return fail(node.source, "type.index-bounds", "The index exceeds the array bounds.");
                    record(file, id).unevaluatedConstant = array.has_value();
                    return element;
                }
                if (array && value && *value < result.table[*array].elements.size())
                    setConstant(file, id, result.table[*array].elements.at(*value));
                if (array && record(file, subscript->index).unevaluatedConstant)
                    record(file, id).unevaluatedConstant = true;
                return element;
            }
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                const auto owner = expression(file, member->operand, fixedType(deferred), false, member->dereference ? ExpressionUse::Value : ExpressionUse::Projection);
                const auto part = memberType(file, id, owner, *member);
                if (record(file, id).builtin == "toBits") {
                    if (member->member.arguments) return fail(node.source, "type.argument-count", "This method takes no compile-time arguments.");
                    if (context != ExpressionUse::Callee) return fail(node.source, "type.float-bit-call", "Call this built-in method directly.");
                }
                if (!member->dereference && context != ExpressionUse::Projection && part != error) {
                    const auto& checked = record(file, id);
                    if (!checkingDefinitions || part != deferred || checked.target || context == ExpressionUse::MutablePlace) {
                        const bool mut = context == ExpressionUse::MutablePlace || checked.receiver == "self!";
                        if (!projectionAccess(file, member->operand, mut)) return error;
                    }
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
                    mutablePostfix(op) ? ExpressionUse::MutablePlace : ExpressionUse::Value
                );
                if (value == error || value == deferred) return value;
                if (op == "!") {
                    if (category(file, postfix->operand) == ValueCategory::Prvalue)
                        return fail(node.source, "type.prvalue-marker", "A prvalue already grants mutable access.");
                    return value;
                }
                const auto& shape = result.table[value];
                if (op == "??") return shape.form == TypeForm::Nullable ? shape.parts.front() : fail(node.source, "type.null-unwrap", "Only nullable values can be unwrapped with `??`.");
                if (op == "++" || op == "--") {
                    if (auto selected = operatorExpression(file, id, op, value)) return *selected;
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
                        return fail(node.source, "type.trait-dereference", "A trait pointer only supports member access with `->`.");
                    if (shape.form == TypeForm::Pointer) return valueTypeAt(shape.parts.front(), node.source);
                    return pointer == deferred || shape.form == TypeForm::Nominal ? deferred : fail(node.source, "type.dereference", "Dereferencing requires a pointer.");
                }
                if (op == "~") {
                    const bool marker = context == ExpressionUse::Consuming;
                    const auto value = expression(file, prefix->operand);
                    if (value == error) return error;
                    if (category(file, prefix->operand, marker) == ValueCategory::Prvalue)
                        return fail(node.source, "type.void-place", marker ? "The `~` marker requires a named place." : "Voiding requires a place.");
                    return marker ? value : result.table.primitive("void");
                }
                if (op == "!") {
                    const auto type = expression(file, prefix->operand);
                    if (integerType(type) || result.table[type].name == "bool")
                        record(file, id).unevaluatedConstant = record(file, prefix->operand).unevaluatedConstant;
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
                    if (auto value = operatorExpression(file, id, op, type)) return *value;
                    return condition(file, prefix->operand, type);
                }
                if (op == "+" || op == "-") {
                    if (op == "-") if (auto suffix = constants.signedSuffix(prefix->operand); !suffix.empty())
                        return constants.number(id, expected, suffix);
                    auto value = expression(file, prefix->operand);
                    const auto& shape = result.table[value];
                    if (value == error) return error;
                    if (auto selected = operatorExpression(file, id, op, value)) return *selected;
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
                            return constantOperationFailure(file, id, value, "type.integer-operation", "This constant negation exceeds its integer range.");
                        record(file, id).constantBits = op == "-" ? (std::uint64_t{0} - *bits) & integer.mask() : *bits;
                    }
                    else if (bits && shape.name.starts_with('f')) {
                        const auto sign = std::uint64_t{1} << (TypeTable::width(shape.name) - 1);
                        record(file, id).constantBits = op == "-" ? *bits ^ sign : *bits;
                    }
                    record(file, id).unevaluatedConstant = record(file, prefix->operand).unevaluatedConstant;
                    return value;
                }
                return deferred;
            }
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return conversion(file, id, *cast, targetType);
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
                if (checkingDefinitions && !known && expected.index <= inferred.index
                    && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source) && !runtimeInput(file, branch->head.condition))
                    record(file, id).instanceSelectedBranch = true;
                controls.push_back({ControlKind::Value, branch->label, {id}, targetType});
                if (known) {
                    const auto chosen = *known ? branch->thenBranch : branch->otherwise;
                    const auto actual = branchType(file, chosen, targetType, false, context);
                    if (const auto* expr = std::get_if<ExprID>(&chosen)) {
                        setConstant(file, id, knownValue(file, *expr, actual));
                        record(file, id).unevaluatedConstant = record(file, *expr).unevaluatedConstant;
                        record(file, id).selectedBranch = *expr;
                    }
                    finishBranches(file, actual);
                    if (current && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source)
                        && targetType.type.index <= inferred.index)
                        local.expressionPatterns[patternSite(file, id.index)] = deferred;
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

        inline ID convertedType(FileID file, ExprID id, ID actual) {
            const auto& conversions = record(file, id).conversions;
            return conversions.empty() ? actual : conversions.back().target;
        }

        inline ID commonResult(SourceRange at, ID a, ID b, ID expected) {
            if (a == error || b == error) return error;
            if (result.table[b].name == "^") return a;
            if (result.table[a].name == "^") return b;
            if (expected != deferred && expected != inferred) return expected;
            if (a == b) return a;
            if (a == deferred || b == deferred) return deferred;
            if (result.table.accepts(a, b, false)) return a;
            if (result.table.accepts(b, a, false)) return b;
            return fail(at, "type.branch-value", "The branches must produce values of a common type.");
        }

        inline void finishBranches(FileID file, ID common) {
            if (common != deferred && common != inferred && common != error && result.table[common].name != "^") {
                const auto& frame = controls.back();
                if (current) if (const auto* target = std::get_if<ExprID>(&frame.target.node)) {
                    auto pattern = frame.expected.pattern;
                    if (frame.expected.type.index <= inferred.index) {
                        std::optional<ID> first;
                        for (auto expr : frame.values) {
                            const auto actual = record(file, expr).type;
                            if (result.table[actual].name == "^") continue;
                            const auto candidate = expressionPattern(file, expr);
                            if (!first) first = candidate;
                            else if (*first != candidate) first = deferred;
                        }
                        pattern = first.value_or(deferred);
                    }
                    local.expressionPatterns[patternSite(file, target->index)] = pattern;
                }
                for (auto expr : frame.values) {
                    auto& checked = record(file, expr);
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
                const auto actual = expression(file, *expr, discarded || expected.type == inferred ? fixedType(deferred) : expected, false, context == ExpressionUse::Index ? context : use);
                return convertedType(file, *expr, actual);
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
            if (current) local.expressionPatterns[patternSite(file, id.index)] = success.pattern;
            const auto& handler = unwrap.handler;
            if (handler.match) {
                if (result.table[source].form == TypeForm::Nullable)
                    return fail(handler.match->arms.empty() ? handler.at.source : handler.match->arms.front().at.source, "type.unwrap-match", "A nullable value has no failure variants to match.", "Write a block handler after `else`.");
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
                    auto help = std::string("Supply the value with `break value;`.");
                    const auto& block = std::get<BlockStmt>(ast(file).stmts[handler.block->index].syntax);
                    if (block.statements.empty() && result.table[payload].form == TypeForm::Nominal)
                        help += " Write " + diagnosticCode(name + " {}") + " for an empty initializer.";
                    return fail(
                        closing(handler.at.source), "type.unwrap-block-value",
                        "Every path through this block handler must leave or supply a value of type " + diagnosticCode(name) + ".",
                        std::move(help)
                    );
                }
                if (value == error) return error;
            }
            else if (handler.action) {
                const auto op = interner.text(*handler.action);
                if (operatorOperandRange && op == "return") operandExits.emplace_back();
                if (reachable && op == "return" && !handler.value) mayReturn = true;
                if (op == "return" && handler.value) {
                    const auto type = expression(file, *handler.value, {returnType, returnPattern});
                    if (reachable && result.table[type].name != "^") mayReturn = true;
                }
                else if (op == "return" && returnType != deferred && result.table[returnType].name != "void") {
                    if (failures.empty()) {
                        if (result.table[returnType].form != TypeForm::Nullable) return fail(handler.at.source, "type.unwrap-return", "The function cannot forward a `null` value.");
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
            if (const auto* fold = std::get_if<FoldExpr>(&syntax); fold && record(file, id).foldPatterns.size() == 1) {
                if (const auto* operand = std::get_if<ExprID>(&fold->operand)) {
                    const ExpansionFrame frame{record(file, id).foldPatterns.front()};
                    return inExpansion(frame, [&] { return category(file, *operand, namedOnly); });
                }
            }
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

        inline ExpressionUse parameterUse(const FunctionDecl* fn, std::size_t slot, bool transfer) const {
            if (transfer) return ExpressionUse::Consuming;
            if (fn && fn->contracts && fn->parameters.items[slot].name) {
                const auto name = fn->parameters.items[slot].name->symbol;
                for (const auto& item : fn->contracts->items)
                    if (!item.path.empty() && item.path.front().symbol == name) return ExpressionUse::Consuming;
            }
            return ExpressionUse::Value;
        }

        inline ExpressionUse parameterUse(const FunctionDecl* fn, std::size_t slot, const SemanticType& signature) const {
            return parameterUse(fn, slot, signature.transfers[slot]);
        }

        inline const ComptimeArgumentList* typeArguments(FileID file, ExprID id) const {
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* name = std::get_if<NameExpr>(&node); name && name->arguments) return &*name->arguments;
            if (const auto* path = std::get_if<PathExpr>(&node); path && path->segment.arguments) return &*path->segment.arguments;
            if (const auto* member = std::get_if<MemberExpr>(&node); member && member->member.arguments) return &*member->member.arguments;
            return nullptr;
        }

        inline const ComptimeArgumentList* pathBaseArguments(FileID file, TypeOrExpr operand) const {
            if (const auto* expr = std::get_if<ExprID>(&operand)) {
                const auto id = ungroup(file, *expr);
                if (const auto* node = std::get_if<TypeOperandExpr>(&ast(file).exprs[id.index].syntax))
                    return pathBaseArguments(file, node->type);
                return typeArguments(file, id);
            }
            const auto& syntax = ast(file).types[std::get<TypeID>(operand).index].syntax;
            if (const auto* group = std::get_if<GroupType>(&syntax)) return pathBaseArguments(file, group->type);
            if (const auto* name = std::get_if<NamedType>(&syntax); name && name->arguments) return &*name->arguments;
            if (const auto* path = std::get_if<PathType>(&syntax); path && path->segment.arguments) return &*path->segment.arguments;
            return nullptr;
        }

        // Runtime and compile-time argument lists share the positional and named slot rules.
        template<typename Arg, typename Params>
        inline std::optional<std::size_t> argumentSlot(
            const Arg& arg,
            std::size_t position,
            bool& named,
            const Params* params,
            std::vector<bool>& supplied,
            std::size_t offset = 0
        ) {
            auto slot = position;
            if (named && !arg.name) {
                fail(arg.at.source, "type.argument-style", "A positional argument cannot follow a named argument.");
                return {};
            }
            if (arg.name) {
                named = true;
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

        template<typename Arg, typename Params>
        inline std::optional<std::size_t> namedSuffix(
            const Arg& args, const Params& parameters, std::vector<std::size_t>& slots,
            std::vector<bool>& fixed, std::size_t offset = 0
        ) {
            bool named = false;
            auto limit = parameters.items.size();
            for (std::size_t i = 0; i < args.size(); ++i) {
                const auto& arg = args[i];
                if (!arg.name && !named) continue;
                const auto slot = argumentSlot(arg, i, named, &parameters, fixed, offset);
                if (!slot) return {};
                slots[i] = *slot - offset;
                limit = std::min(limit, slots[i]);
            }
            return limit;
        }

        struct FormatPieceArgument {
            SourceRange source;
            std::string literal;
            std::string spelling;
        };

        inline ID formatPiece(const FormatPieceArgument& piece, const GenericFunction& generic, const std::vector<ID>& values,
            std::size_t slot, std::optional<ID> owner, std::optional<ID> trait) {
            const auto& parameter = result.table[generic.parameters[slot]];
            if (parameter.form != TypeForm::ValueParameter)
                return fail(piece.source, "type.argument-type", "A formatted text piece is a compile-time value.");
            const auto expected = specializeMember(substitute(generic, parameter.parts.front(), values), owner, trait);
            if (expected.index <= inferred.index) return expected;
            TypedExpression checked;
            const auto actual = LiteralTyper{result.table, result.diagnostics, piece.source, checked}.quoted(piece.literal, false, expected);
            if (actual == error) return error;
            if (!result.table.accepts(expected, actual, true) || !checked.constantValue || result.table[expected].form == TypeForm::Slice)
                return mismatch(piece.source, expected, actual);
            return *checked.constantValue;
        }

        struct NormalizedCall {
            Arguments arguments;
            std::vector<FormatPieceArgument> pieces;
            std::vector<ExpansionFrame> frames{};
            std::vector<std::optional<ID>> actual{};

            inline std::optional<ID> checked(std::size_t index) const {
                return index < actual.size() ? actual[index] : std::nullopt;
            }

            inline void remember(std::size_t index, ID type) {
                actual.resize(arguments.items.size());
                actual[index] = type;
            }
        };

        inline std::optional<NormalizedCall> normalizeCall(FileID file, const Arguments& source) {
            NormalizedCall result{Arguments{source.at, {}, source.errors}, {}};
            bool named = false;
            for (const auto& item : source.items) {
                named |= item.name.has_value();
                const auto* format = item.value ? std::get_if<FormatExpr>(&ast(file).exprs[item.value->index].syntax) : nullptr;
                if (!format) {
                    if (!item.expansion || !item.value) {
                        result.arguments.items.push_back(item);
                        result.frames.push_back(expansionContext());
                    }
                    else {
                        if (named) {
                            fail(item.at.source, "type.positional-argument-order", "Positional arguments must precede named arguments.");
                            return {};
                        }
                        const auto frames = expand(item.at.source);
                        if (!frames) return {};
                        auto expanded = item;
                        expanded.expansion = false;
                        for (const auto& frame : *frames) {
                            result.arguments.items.push_back(expanded);
                            result.frames.push_back(frame);
                        }
                    }
                    continue;
                }
                if (named || !result.pieces.empty()) {
                    fail(item.at.source, "type.formatted-argument", named ? "A formatted string must be a positional argument." : "A call can have only one formatted string.");
                    return {};
                }
                const auto opening = interner.text(format->opening);
                const bool raw = opening.contains('r') || opening.contains('#');
                auto start = item.at.source;
                start.begin += interner.text(format->opening).size();
                start.end = start.begin;
                auto text = raw ? std::string("r\"") : std::string("\"");
                const auto append = [&] {
                    const auto literal = text + '"';
                    result.pieces.push_back({start, literal, raw ? std::string(opening.substr(1)) + text.substr(2) + '"'
                        + std::string(std::ranges::count(opening, '#'), '#') : literal});
                    text = raw ? "r\"" : "\"";
                };
                for (const auto& piece : format->pieces) {
                    if (const auto* literal = std::get_if<FormatText>(&piece)) {
                        start.end = literal->at.source.end;
                        const auto spelling = interner.text(literal->spelling);
                        for (std::size_t i = 0; i < spelling.size(); ++i) {
                            text += spelling[i];
                            if (!raw && spelling[i] == '\\' && i + 1 < spelling.size()) {
                                // A Unicode escape owns its braces. Leave doubled
                                // literal braces to the formatted string here.
                                text += spelling[++i];
                                if (spelling[i] == 'u' && i + 1 < spelling.size() && spelling[i + 1] == '{')
                                    do { text += spelling[++i]; } while (i + 1 < spelling.size() && spelling[i] != '}');
                            }
                            else if ((spelling[i] == '{' || spelling[i] == '}') && i + 1 < spelling.size() && spelling[i + 1] == spelling[i]) ++i;
                        }
                    }
                    else {
                        const auto& hole = std::get<Interpolation>(piece);
                        append();
                        result.arguments.items.push_back({hole.at, {}, hole.expression, false, false, hole.errors});
                        result.frames.push_back(expansionContext());
                        start.begin = start.end = hole.at.source.end;
                    }
                }
                append();
            }
            return result;
        }

        inline bool distribute(const Arguments& args, const Parameters* params, std::size_t count, std::vector<std::size_t>& slots, bool receiver = false) {
            std::vector<bool> supplied(count);
            if (receiver) supplied.front() = true;
            bool named = false;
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
        enum struct SignatureUse { Call, OperatorCandidate };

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

        inline std::optional<std::size_t> functionInstance(SourceRange site, DeclarationRef ref, const std::vector<ID>& args, ID signature, std::optional<ID> owner,
            const std::vector<std::size_t>& parameterSlots = {}) {
            if ((owner && !permittedComponents(*owner, site)) || !permittedComponents(signature, site)) return {};
            const auto& declaration = syntaxOf(ref);
            if (const auto* fn = std::get_if<FunctionDecl>(&declaration)) {
                if (!permits(ref, fn->condition, fn->name, fn->comptimeParameters, args, owner, site)) return {};
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&declaration); op && op->condition) {
                if (!permits(ref, op->condition, {}, op->comptimeParameters, args, owner, site)) return {};
            }
            auto instanceArguments = args;
            if (const auto* fn = std::get_if<FunctionDecl>(&declaration); fn && runtimePacks(fn->parameters)) {
                const auto& shape = result.table[signature];
                std::vector<std::vector<ID>> groups(fn->parameters.items.size());
                for (std::size_t i = 0; i < parameterSlots.size(); ++i)
                    groups[parameterSlots[i]].push_back(shape.parts[i + 1]);
                for (std::size_t i = 0; i < groups.size(); ++i)
                    if (fn->parameters.items[i].pack) instanceArguments.push_back(result.table.pack(std::move(groups[i])));
            }
            const auto key = std::make_pair(Site{ref.file, ref.declaration.index}, std::move(instanceArguments));
            auto found = instanceIDs.find(key);
            if (found == instanceIDs.end()) {
                std::optional<std::size_t> parent;
                if (current && currentID < result.instances.size() && current == &result.instances[currentID] && current->contains(site)) parent = currentID;
                std::size_t recursiveDepth = 1;
                for (auto ancestor = parent; ancestor; ancestor = result.instances[*ancestor].parent) {
                    const auto& caller = result.instances[*ancestor];
                    if (caller.source.file != ref.file || caller.declaration != ref.declaration) continue;
                    recursiveDepth += caller.recursiveDepth;
                    if (recursiveDepth > maxInstantiationDepth) {
                        fail(depthDiagnostic(site));
                        return {};
                    }
                    break;
                }
                countInstance(site);
                found = instanceIDs.emplace(key, result.instances.size()).first;
                result.instances.push_back({ast(ref.file).decls[ref.declaration.index].source, ref.declaration, args, signature, parent});
                result.instances.back().recursiveDepth = recursiveDepth;
                result.instances.back().parameterSlots = parameterSlots;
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

        inline bool compatibleQuote(std::string_view spelling, bool character, ID expected, bool constant) {
            std::vector<Diagnostic> ignored;
            TypedExpression checked;
            const auto use = constant ? LiteralTyper::Use::ConstantProbe : LiteralTyper::Use::Probe;
            return LiteralTyper{result.table, ignored, {}, checked}.quoted(spelling, character, expected, use) != error;
        }

        inline std::optional<bool> compatibleLiteral(FileID file, ExprID expr, ID want, bool constant) {
            expr = ungroup(file, expr);
            const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[expr.index].syntax);
            if (literal) {
                const auto token = interner.text(literal->spelling);
                if (literal->tokenKind == TokenKind::String || literal->tokenKind == TokenKind::Character)
                    return compatibleQuote(token, literal->tokenKind == TokenKind::Character, want, constant);
                if (token == "true" || token == "false") return result.table[want].name == "bool";
                if (token == "void") return result.table[want].form == TypeForm::Nullable;
                if (literal->tokenKind == TokenKind::Integer || literal->tokenKind == TokenKind::Float) {
                    const auto suffix = NumericLiteral(token, literal->tokenKind == TokenKind::Float).suffix;
                    return (suffix.empty() || result.table[want].name == suffix) && literals(file).fits(expr, want);
                }
            }
            if (literals(file).matches(expr)) return literals(file).fits(expr, want);
            return {};
        }

        template<typename Apply>
        inline bool argumentTrial(Apply apply) {
            return checkingTrial([&](TypeChecker& trial) {
                return apply(trial).index > inferred.index
                    && std::ranges::none_of(trial.result.diagnostics, [](const Diagnostic& diagnostic) {
                        return diagnostic.severity == DiagnosticSeverity::Error;
                    });
            });
        }

        inline bool writtenTraitCombination(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                const auto& syntax = ast(file).types[id->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) return writtenTraitCombination(file, group->type);
                return std::holds_alternative<TraitCombinationType>(syntax) || std::holds_alternative<TraitFoldType>(syntax);
            }
            const auto id = ungroup(file, std::get<ExprID>(operand));
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) return writtenTraitCombination(file, wrapped->type);
            if (const auto* fold = std::get_if<FoldExpr>(&syntax)) {
                const auto op = interner.text(fold->operation);
                if (op != "|" && op != "&") return false;
                if (const auto* pattern = std::get_if<ExprID>(&fold->operand)) return namesType(file, *pattern);
                return true;
            }
            const auto* binary = std::get_if<BinaryExpr>(&syntax);
            if (!binary) return false;
            const auto op = interner.text(binary->operation);
            return (op == "|" || op == "&")
                && (namesType(file, binary->left) || writtenTraitCombination(file, binary->left))
                && (namesType(file, binary->right) || writtenTraitCombination(file, binary->right));
        }

        inline bool comptimeKind(FileID file, TypeOrExpr operand, ID parameter) {
            const auto& want = result.table[parameter];
            const auto* expr = std::get_if<ExprID>(&operand);
            const auto* name = expr ? use(file, ungroup(file, *expr)) : use(file, std::get<TypeID>(operand));
            const auto* ref = identity(name);
            bool trait = writtenTraitCombination(file, operand);
            if (ref) {
                const auto& node = syntaxOf(*ref);
                const auto* alias = std::get_if<AliasDecl>(&node);
                trait |= std::holds_alternative<TraitDecl>(node) || (alias && alias->trait);
            }
            if (const auto pack = packBinding(name); pack != deferred) {
                const auto form = result.table[pack].form;
                if (form == TypeForm::ValueArgument || form == TypeForm::ValueParameter)
                    return want.form == TypeForm::ValueParameter;
                trait |= form == TypeForm::Trait || form == TypeForm::TraitCombination;
            }
            if (name && name->target.binding) {
                const auto& bindings = lexicalBindings(*name);
                const auto found = bindings.find({name->target.binding->file, name->target.binding->begin});
                if (found != bindings.end()) {
                    const auto bound = specializeBinding(found->second, name->range);
                    const auto form = result.table[bound].form;
                    trait |= traitKindParameters.contains(bound) || form == TypeForm::Trait || form == TypeForm::TraitCombination;
                }
            }
            const bool typeKind = trait || !expr || namesType(file, *expr);
            if (expr && std::holds_alternative<LiteralExpr>(ast(file).exprs[expr->index].syntax) &&
                interner.text(std::get<LiteralExpr>(ast(file).exprs[expr->index].syntax).spelling) == "void")
                return !traitKindParameters.contains(parameter);
            if (want.form == TypeForm::ValueParameter) return !typeKind;
            return typeKind && traitKindParameters.contains(parameter) == trait;
        }

        struct PendingComptimeArgument {
            const ComptimeArgument* argument = nullptr;
            ExpansionFrame frame;
        };

        inline std::optional<ID> explicitArguments(
            FileID file,
            const ComptimeArgumentList& list,
            const ComptimeParameterList& params,
            const GenericFunction& generic,
            std::vector<ID>& types,
            std::vector<bool>& fixed,
            std::optional<ID> owner = {},
            std::optional<ID> trait = {},
            std::vector<PendingComptimeArgument>* pending = nullptr,
            std::vector<ID>* patterns = nullptr,
            const std::vector<FormatPieceArgument>& pieces = {},
            std::vector<ValueSpelling>* spellings = nullptr
        ) {
            // On a method, only the trailing parameters are named by this list.
            // Keep the outer slots available to substitute dependent value types.
            const auto offset = types.size() - params.items.size();
            std::vector<ComptimeArgument> arguments;
            std::vector<const ComptimeArgument*> original;
            std::vector<ExpansionFrame> frames;
            std::vector<const FormatPieceArgument*> text;
            const auto append = [&](const ComptimeArgument& arg, const ComptimeArgument* from, ExpansionFrame frame,
                const FormatPieceArgument* piece = nullptr) {
                arguments.push_back(arg);
                original.push_back(from);
                frames.push_back(std::move(frame));
                text.push_back(piece);
            };
            bool sawNamed = false;
            for (const auto& item : list.items) {
                const auto* arg = std::get_if<ComptimeArgument>(&item);
                if (!arg) return deferred;
                sawNamed |= arg->name.has_value();
                if (arg->expansion) {
                    if (!arg->value) return error;
                    const auto at = arg->at.source;
                    if (sawNamed) return fail(at, "type.positional-argument-order", "Positional arguments must precede named arguments.");
                    const auto count = result.diagnostics.size();
                    const auto expanded = expand(at);
                    if (!expanded) return result.diagnostics.size() == count ? deferred : error;
                    for (const auto& frame : *expanded) append(*arg, arg, frame);
                }
                else append(*arg, arg, expansionContext());
            }
            for (const auto& piece : pieces) append({{piece.source}, {}, {}, false, false, {}},
                nullptr, expansionContext(), &piece);
            const auto sourceSpelling = [&](std::size_t item) -> ValueSpelling {
                if (text[item]) return {text[item]->spelling};
                return arguments[item].value ? literalSpelling(file, *arguments[item].value) : ValueSpelling{};
            };
            const auto formattedValue = [&](std::size_t item, std::size_t slot) {
                const auto& parameter = result.table[generic.parameters[slot]];
                if (parameter.form == TypeForm::ValueParameter && substitute(generic, parameter.parts.front(), types) == deferred) {
                    for (std::size_t j = offset; j < slot; ++j) {
                        if (types[j] != deferred || !fixed[j] || params.items[j - offset].defaults.empty()) continue;
                        types[j] = defaultArgument(params, generic, types, j, owner, trait);
                        if (types[j] == error) return error;
                    }
                }
                return formatPiece(*text[item], generic, types, slot, owner, trait);
            };
            std::vector<const ComptimeArgument*> supplied(types.size());
            if (std::ranges::any_of(params.items, &ComptimeParameter::pack)) {
                std::vector<std::size_t> slots(arguments.size());
                const auto limit = namedSuffix(arguments, params, slots, fixed, offset);
                if (!limit) return error;
                const auto count = static_cast<std::size_t>(std::ranges::find_if(arguments, [](const auto& a) { return a.name.has_value(); }) - arguments.begin());
                std::vector<ArgumentSlot> available;
                std::vector<bool> defaults;
                for (std::size_t i = 0; i < *limit; ++i) available.push_back({params.items[i].pack, true});
                for (const auto& arg : arguments) defaults.push_back(arg.useDefault);
                std::map<std::pair<std::size_t, std::size_t>, bool> compatibility;
                const auto plan = distributePrefix(available, count, defaults, [&](std::size_t slot, std::size_t arg, std::size_t, bool started) {
                    const auto id = generic.parameters[offset + slot];
                    if (arguments[arg].useDefault) return !started && !params.items[slot].defaults.empty();
                    const auto [entry, fresh] = compatibility.try_emplace({slot, arg});
                    if (!fresh) return entry->second;
                    const auto& parameter = result.table[id];
                    if (text[arg] ? parameter.form != TypeForm::ValueParameter :
                        !arguments[arg].value || !inExpansion(frames[arg], [&] { return comptimeKind(file, *arguments[arg].value, id); }))
                        return false;
                    if (parameter.form != TypeForm::ValueParameter) return entry->second = true;
                    const auto want = specializeMember(substitute(generic, parameter.parts.front(), types), owner, trait);
                    if (!concreteType(want)) return entry->second = true;
                    if (text[arg]) return entry->second = compatibleQuote(text[arg]->literal, false, want, true);
                    const auto expr = std::get<ExprID>(*arguments[arg].value);
                    const auto bound = inExpansion(frames[arg], [&] { return valueBinding(use(file, ungroup(file, expr))); });
                    if (result.table[bound].form == TypeForm::ValueArgument)
                        return entry->second = result.table.accepts(want, result.table[bound].parts.front(), true);
                    if (const auto compatible = compatibleLiteral(file, expr, want, true))
                        return entry->second = *compatible;
                    entry->second = argumentTrial([&](TypeChecker& trial) {
                        return trial.inExpansion(frames[arg], [&] {
                            return trial.comptimeArgument(file, expr, generic, types, offset + slot, owner, trait);
                        });
                    });
                    return entry->second;
                });
                if (plan.result != ArgumentDistribution::Unique) {
                    const auto at = count ? arguments[plan.conflict].at.source : list.at.source;
                    return fail(at, plan.result == ArgumentDistribution::None ? "type.argument-distribution" : "type.argument-ambiguity",
                        plan.result == ArgumentDistribution::None ? "These compile-time arguments cannot be assigned to the parameters."
                        : "These compile-time arguments can be assigned to more than one parameter. Name a parameter to resolve the ambiguity.");
                }
                std::copy(plan.slots.begin(), plan.slots.end(), slots.begin());
                std::vector<std::vector<std::size_t>> received(params.items.size());
                for (std::size_t i = 0; i < slots.size(); ++i) received[slots[i]].push_back(i);
                for (std::size_t i = 0; i < received.size(); ++i) {
                    const auto slot = offset + i;
                    if (received[i].empty()) continue;
                    fixed[slot] = true;
                    const auto first = received[i].front();
                    if (arguments[first].useDefault) {
                        if (params.items[i].defaults.empty())
                            return fail(arguments[first].at.source, "type.argument-default", "This compile-time parameter has no default.");
                        continue;
                    }
                    std::vector<ID> elements;
                    for (const auto item : received[i]) {
                        if (spellings) {
                            if (params.items[i].pack) (*spellings)[slot].elements.push_back(sourceSpelling(item));
                            else (*spellings)[slot] = sourceSpelling(item);
                        }
                        const auto& parameter = result.table[generic.parameters[slot]];
                        if (text[item]) elements.push_back(formattedValue(item, slot));
                        else if (arguments[item].value) {
                            const auto operand = *arguments[item].value;
                            if (!params.items[i].pack && pending && parameter.form == TypeForm::ValueParameter
                                && substitute(generic, parameter.parts.front(), types) == deferred) {
                                // Keep the original AST argument alive until deduction is complete.
                                pending->resize(types.size());
                                (*pending)[slot] = {original[item], frames[item]};
                                break;
                            }
                            elements.push_back(inExpansion(frames[item], [&] {
                                return comptimeArgument(file, operand, generic, types, slot, owner, trait, arguments[item].expansion);
                            }));
                        }
                        if (!elements.empty() && elements.back().index <= inferred.index) return elements.back();
                    }
                    if (params.items[i].pack) types[slot] = result.table.pack(std::move(elements));
                    else if (!elements.empty()) types[slot] = elements.front();
                }
                return {};
            }
            std::vector<std::size_t> frameOf(types.size(), arguments.size());
            bool named = false;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                const auto slot = argumentSlot(arg, i, named, &params, fixed, offset);
                if (!slot) return error;
                if (arg.useDefault) {
                    if (params.items[*slot - offset].defaults.empty())
                        return fail(arg.at.source, "type.argument-default", "This compile-time parameter has no default.");
                }
                else if (arg.value || text[i]) {
                    supplied[*slot] = original[i];
                    frameOf[*slot] = i;
                }
            }
            // Named arguments can arrive in any order. Resolve their types in
            // declaration order, after binding the preceding type parameters.
            for (std::size_t i = offset; i < supplied.size(); ++i) {
                if (spellings && frameOf[i] != arguments.size()) (*spellings)[i] = sourceSpelling(frameOf[i]);
                if (frameOf[i] != arguments.size() && text[frameOf[i]]) {
                    types[i] = formattedValue(frameOf[i], i);
                    if (types[i].index <= inferred.index) return types[i];
                    continue;
                }
                if (!supplied[i]) continue;
                const auto& parameter = result.table[generic.parameters[i]];
                if (parameter.form == TypeForm::ValueParameter && substitute(generic, parameter.parts.front(), types) == deferred) {
                    // A call can still deduce a preceding type from runtime
                    // arguments. Other declarations only have defaults left.
                    if (pending) {
                        pending->resize(supplied.size());
                        (*pending)[i] = {supplied[i], frames[frameOf[i]]};
                        continue;
                    }
                    for (std::size_t j = offset; j < i; ++j) {
                        if (types[j] != deferred || params.items[j - offset].defaults.empty()) continue;
                        types[j] = defaultArgument(params, generic, types, j, owner, trait);
                        if (types[j] == error) return error;
                    }
                    if (substitute(generic, parameter.parts.front(), types) == deferred)
                        return fail(list.at.source, "type.deduction-missing", "Supply the type of this compile-time argument.");
                }
                types[i] = inExpansion(frames[frameOf[i]], [&] {
                    return comptimeArgument(file, *supplied[i]->value, generic, types, i, owner, trait, supplied[i]->expansion);
                });
                if (types[i] == error || types[i] == deferred) return types[i];
                if (current && patterns && parameter.form == TypeForm::Parameter)
                    (*patterns)[i] = inExpansion(frames[frameOf[i]], [&] { return writtenPattern(file, *supplied[i]->value, types[i]); });
            }
            return {};
        }

        struct DeductionInput {
            ExprID id;
            ID pattern;
            ArgumentKind kind;
            ExpressionUse use;
            std::optional<ID> actual{};
            const ExpansionFrame* expansion = nullptr;
        };

        struct Deduction {
            const ComptimeParameterList& params;
            const GenericFunction& generic;
            std::vector<ID> types = std::vector<ID>(params.items.size(), deferred);
            std::vector<bool> fixed = std::vector<bool>(types.size());
            std::vector<PendingComptimeArgument> pending{};
            std::vector<DeductionInput> inputs{};
            std::vector<ID> argumentPatterns = std::vector<ID>(types.size(), deferred);
            std::vector<ValueSpelling> spellings{};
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
            ArgumentFailure* rejected = nullptr,
            ID expectedClosure = deferred,
            SignatureUse use = SignatureUse::Call
        ) {
            auto& [params, generic, types, fixed, pending, inputs, argumentPatterns, spellings] = call;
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
                if (result.table[actual].name == "^") return {};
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
                if (use == SignatureUse::OperatorCandidate && input.actual && input.use != ExpressionUse::Index) return deferred;
                return mismatch(at, input.pattern, actual);
            };
            const auto resolveArgument = [&](std::size_t slot) {
                const auto owner = ownerPattern ? substitute(generic, *ownerPattern, types) : deferred;
                const auto bound = concreteType(owner) ? std::optional{owner} : traitOwner;
                if (!pending.empty() && pending[slot].argument) {
                    const auto& argument = pending[slot];
                    return inExpansion(argument.frame, [&] {
                        return comptimeArgument(file, *argument.argument->value, generic, types, slot, bound, trait);
                    });
                }
                return defaultArgument(params, generic, types, slot, bound, trait, spellings.empty() ? nullptr : &spellings[slot]);
            };
            if (expectedClosure != deferred) {
                const auto match = generic.match(result.table, generic.signature, expectedClosure, types, fixed);
                if (match != GenericFunction::Match::Success)
                    return fail(ast(file).exprs[id.index].source,
                        match == GenericFunction::Match::Conflict ? "type.deduction-conflict" : "type.callable-signature",
                        "The expected closure signature does not match this declaration.");
            }
            const auto inInput = [&](const DeductionInput& input, auto action) {
                if (input.expansion) return inExpansion(*input.expansion, action);
                return action();
            };
            const auto explicitTypes = types;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Typed) continue;
                const auto context = substitute(generic, input.pattern, explicitTypes);
                const auto actual = input.actual ? *input.actual : inInput(input, [&] { return expression(file, input.id, contextual(input.pattern, context), true, input.use); });
                if (auto issue = inInput(input, [&] { return deduce(input, actual, fixed); })) return *issue;
                input.actual = actual;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall) continue;
                const auto actual = input.actual ? *input.actual :
                    inInput(input, [&] { return nestedCallType(file, input.id, DeductionMode::Independent); });
                if (actual == deferred) continue;
                if (auto issue = inInput(input, [&] { return deduce(input, actual, fixed); })) return *issue;
                input.actual = actual;
            }
            if (mode == DeductionMode::Independent && std::ranges::find(types, deferred) != types.end()) return deferred;
            if (expected.operandProbe) {
                for (std::size_t i = 0; i < types.size(); ++i) {
                    const auto parameter = generic.parameters[i];
                    if (types[i] == deferred && !fixed[i] && (patterns.front() == parameter || hasTypeArgument(patterns.front(), parameter))) {
                        operandNeedsContext = true;
                        return deferred;
                    }
                }
            }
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
                const auto actual = inInput(input, [&] { return expression(file, input.id); });
                if (auto issue = inInput(input, [&] { return deduce(input, actual, locked); })) return *issue;
                if (substitute(generic, input.pattern, types) == actual) input.actual = actual;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall || input.actual || substitute(generic, input.pattern, types) != deferred) continue;
                // With no outer context, an inner call may still have a natural string type or a default of its own.
                const auto actual = inInput(input, [&] { return nestedCallType(file, input.id, DeductionMode::WithDefaults); });
                if (actual == deferred) continue;
                if (auto issue = inInput(input, [&] { return deduce(input, actual, locked); })) return *issue;
                input.actual = actual;
            }
            // A dependent runtime argument can still deduce an omitted parameter.
            // Keep the bindings already proved by the other arguments without choosing a default for it.
            if (checkingDefinitions && std::ranges::any_of(inputs, [](const DeductionInput& input) {
                return (input.kind == ArgumentKind::Typed || input.kind == ArgumentKind::GenericCall)
                    && (!input.actual || *input.actual == deferred);
            })) return deferred;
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
            if (expectedClosure != deferred && runtimeType(signature) != runtimeType(expectedClosure))
                return fail(ast(file).exprs[id.index].source, "type.callable-signature",
                    "The instantiated signature does not match the expected closure signature.");
            bool valid = true;
            for (const auto& input : inputs) {
                if (input.use == ExpressionUse::Index && input.actual) continue; // Already converted to usize or a range.
                const auto want = substitute(generic, input.pattern, types);
                const auto actual = inInput(input, [&] {
                    return input.actual ? finish(file, input.id, *input.actual, want, true) : expression(file, input.id, contextual(input.pattern, want), true, input.use);
                });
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
                local.expressionPatterns[patternSite(file, id.index)] = pattern;
            }
            return valid ? signature : error;
        }

        inline ID expectedClosureType(ID expected) const {
            auto want = result.table.valueType(expected);
            if (result.table[want].form == TypeForm::Nullable) want = result.table[want].parts.front();
            return result.table[want].form == TypeForm::Closure ? want : deferred;
        }

        inline ID packedCallable(const Parameters& params, SourceRange at, Deduction& deduction, ID expected, std::vector<std::size_t>& slots) {
            const auto& generic = deduction.generic;
            auto& table = result.table;
            const auto pattern = table[generic.signature];
            const auto context = table[expected];
            std::vector<ArgumentSlot> available;
            std::vector<std::optional<std::size_t>> packSlots;
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto written = table.valueType(pattern.parts[i + 1]);
                const auto found = std::ranges::find(generic.parameters, written);
                const auto pack = params.items[i].pack;
                std::optional<std::size_t> binding;
                std::optional<std::size_t> length;
                if (pack && found != generic.parameters.end() && packParameters.contains(written)) {
                    binding = static_cast<std::size_t>(found - generic.parameters.begin());
                    const auto& value = table[deduction.types[*binding]];
                    if (value.form == TypeForm::Pack) length = value.parts.size();
                }
                available.push_back({pack, false, length});
                packSlots.push_back(binding);
            }
            if (expected == deferred) {
                for (std::size_t i = 0; i < available.size(); ++i) {
                    const auto& slot = available[i];
                    if (slot.pack && !slot.length)
                        return fail(at, "type.callable-signature", "Supply an expected closure type to determine the runtime pack length.");
                    slots.insert(slots.end(), slot.length.value_or(1), i);
                }
            } else {
                const auto count = context.parts.size() - 1;
                const auto plan = distributePrefix(available, count, std::vector<bool>(count),
                    [&](std::size_t slot, std::size_t parameter, std::size_t element, bool) {
                        if (pattern.transfers[slot] != context.transfers[parameter]) return false;
                        const auto written = table.valueType(pattern.parts[slot + 1]);
                        const auto actual = table.valueType(context.parts[parameter + 1]);
                        if ((table[pattern.parts[slot + 1]].form == TypeForm::Mutable) != (table[context.parts[parameter + 1]].form == TypeForm::Mutable)) return false;
                        if (const auto binding = packSlots[slot]) {
                            const auto& value = table[deduction.types[*binding]];
                            return value.form != TypeForm::Pack || (element < value.parts.size() && table.valueType(value.parts[element]) == actual);
                        }
                        auto trial = deduction.types;
                        return generic.match(table, written, actual, trial, deduction.fixed) == GenericFunction::Match::Success;
                    });
                if (plan.result != ArgumentDistribution::Unique)
                    return fail(at, "type.callable-signature", plan.result == ArgumentDistribution::Ambiguous
                        ? "The closure parameters have more than one distribution among the runtime packs."
                        : "The closure parameters cannot be distributed among the function's parameters.");
                slots = plan.slots;
            }
            auto shape = pattern;
            shape.parts.resize(1);
            shape.transfers.clear();
            std::size_t index = 0;
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto end = std::ranges::upper_bound(slots, i) - slots.begin();
                const auto count = static_cast<std::size_t>(end) - index;
                if (const auto binding = packSlots[i]) {
                    std::vector<ID> elements;
                    if (expected != deferred) {
                        for (std::size_t j = 0; j < count; ++j) elements.push_back(table.valueType(context.parts[index + j + 1]));
                        const auto pack = table.pack(elements);
                        if (deduction.types[*binding] != deferred && deduction.types[*binding] != pack)
                            return fail(at, "type.deduction-conflict", "The closure parameters deduce different elements for the same type pack.");
                        deduction.types[*binding] = pack;
                        deduction.fixed[*binding] = true;
                    } else elements = table[deduction.types[*binding]].parts;
                    const bool writable = table[pattern.parts[i + 1]].form == TypeForm::Mutable;
                    for (auto element : elements) shape.parts.push_back(bindingType(element, writable));
                } else shape.parts.insert(shape.parts.end(), count, pattern.parts[i + 1]);
                shape.transfers.insert(shape.transfers.end(), count, pattern.transfers[i]);
                index += count;
            }
            // A return such as Ts[0] can be resolved once the closure
            // parameters have fixed Ts. Leave other parameters deducible.
            auto known = generic.parameters;
            for (std::size_t i = 0; i < known.size(); ++i)
                if (deduction.types[i] != deferred) known[i] = deduction.types[i];
            shape.parts.front() = substitute(generic, shape.parts.front(), known);
            if (shape.parts.front().index <= inferred.index) return shape.parts.front();
            return table.intern(std::move(shape));
        }

        inline ID genericValue(FileID file, ExprID id, DeclarationRef ref, const FunctionDecl& fn,
            const ComptimeParameterList& params, const GenericFunction& generic, ID expected,
            std::optional<ID> ownerPattern = {}, ID explicitOwner = deferred) {
            if (generic.signature.index <= inferred.index) return generic.signature;
            auto shaped = generic;
            Deduction deduction{params, shaped};
            deduction.spellings.resize(deduction.types.size());
            auto& checked = record(file, id);
            const auto traitOwner = checked.traitOwner;
            const auto trait = checked.trait;
            if (explicitOwner != deferred) {
                if (explicitOwner == error) return error;
                const auto& bound = result.table[explicitOwner].parts;
                if (bound.size() > deduction.types.size()) return deferred;
                std::copy(bound.begin(), bound.end(), deduction.types.begin());
                std::fill_n(deduction.fixed.begin(), bound.size(), true);
            }
            if (const auto* list = typeArguments(file, id)) {
                if (!fn.comptimeParameters) return fail(list->at.source, "type.argument-count", "This member takes no compile-time arguments.");
                if (auto issue = explicitArguments(file, *list, *fn.comptimeParameters, generic, deduction.types, deduction.fixed,
                    explicitOwner == deferred ? traitOwner : std::optional{explicitOwner}, trait,
                    &deduction.pending, &deduction.argumentPatterns, {}, &deduction.spellings)) return *issue;
            }
            const auto at = ast(file).exprs[id.index].source;
            const auto context = expectedClosureType(expected);
            std::vector<std::size_t> slots;
            if (runtimePacks(fn.parameters)) {
                shaped.signature = packedCallable(fn.parameters, at, deduction, context, slots);
                if (shaped.signature.index <= inferred.index) return shaped.signature;
            }
            const auto sig = deduceSignature(file, id, fixedType(deferred), deduction, DeductionMode::Final,
                ownerPattern, traitOwner, trait, nullptr, context);
            if (sig.index <= inferred.index) return sig;
            std::optional<ID> owner;
            if (ownerPattern) owner = runtimeType(substitute(generic, *ownerPattern, deduction.types));
            if (!requirements(params, deduction.types, at, owner ? owner : traitOwner, trait)) return error;
            const auto firstNewInstance = result.instances.size();
            if (traitOwner && trait) {
                if (validatingDefault()) return deferred;
                const auto concrete = runtimeType(*traitOwner);
                const auto* impl = implementation(concrete, runtimeType(*trait));
                if (!impl) return deferred;
                for (auto& argument : deduction.types) argument = runtimeType(argument);
                const auto target = traitMethod(concrete, *impl, ref, at, deduction.types,
                    runtimePacks(fn.parameters) ? runtimeType(sig) : deferred, slots);
                if (!target) return error;
                checked.target = target->declaration;
                checked.instance = target->instance;
            }
            else {
                checked.target = ref;
                checked.instance = functionInstance(at, ref, deduction.types, runtimeType(sig), owner, slots);
            }
            if (!checked.instance) return error;
            if (*checked.instance >= firstNewInstance) result.instances[*checked.instance].callSpelling = deduction.spellings;
            checked.comptimeSpelling = std::move(deduction.spellings);
            return sig;
        }

        struct RuntimeDistribution {
            ID signature = error;
            std::vector<std::size_t> slots;
            std::vector<std::size_t> parameterSlots;
            std::vector<std::optional<ID>> actual;
            std::vector<std::pair<std::size_t, ExprID>> defaults;
        };

        inline bool compatibleContextualPattern(FileID file, ExprID expr, ID want) {
            auto& table = result.table;
            const auto& shape = table[want];
            if (want.index <= inferred.index || shape.form == TypeForm::Parameter || shape.form == TypeForm::PackElement
                || shape.form == TypeForm::TraitSelf) return true;
            expr = ungroup(file, expr);
            if (literals(file).matches(expr)) return literals(file).fits(expr, want);
            const auto& syntax = ast(file).exprs[expr.index].syntax;
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) {
                const auto token = interner.text(literal->spelling);
                if (token == "void") return shape.form == TypeForm::Nullable;
                if (literal->tokenKind == TokenKind::String) {
                    if (shape.form != TypeForm::Array && shape.form != TypeForm::Slice
                        && shape.form != TypeForm::Pointer && shape.form != TypeForm::Nullable) return false;
                    if (shape.form == TypeForm::Array && concreteType(shape.parts.front()))
                        return compatibleQuote(token, false, want, false);
                } else if (literal->tokenKind == TokenKind::Character) return false;
            }
            const auto* members = membersOf(want);
            if (const auto* initializer = std::get_if<InitializerExpr>(&syntax)) {
                if (shape.form == TypeForm::Array) {
                    if (initializer->named) return false;
                    if (!shape.length || initializer->hole) return true;
                    if (std::ranges::any_of(initializer->items, [](const InitializerItem& item) { return item.expansion || item.spread; }))
                        return true;
                    if (std::ranges::none_of(initializer->items, [](const InitializerItem& item) { return item.repeat.has_value(); }))
                        return initializer->items.size() == *shape.length;
                    return argumentTrial([&](TypeChecker& trial) {
                        auto remaining = *shape.length;
                        const auto usize = trial.result.table.primitive("usize");
                        for (const auto& item : initializer->items) {
                            std::uint64_t count = 1;
                            if (item.repeat) {
                                if (trial.expression(file, *item.repeat, fixedType(usize)) == error) return error;
                                const auto bits = trial.record(file, *item.repeat).constantBits;
                                if (!bits || !*bits) return error;
                                count = *bits;
                            }
                            if (count > remaining) return error;
                            remaining -= count;
                        }
                        return remaining == 0 ? want : error;
                    });
                }
                if (!members) return false;
                if (members->enumeration) return initializer->named && initializer->items.empty();
                if (!initializer->named) return members->positional;
                return std::ranges::all_of(initializer->items, [&](const InitializerItem& item) {
                    return !item.field || members->names.contains(item.field->symbol);
                });
            }
            const NameExpr* name = std::get_if<NameExpr>(&syntax);
            if (const auto* call = std::get_if<CallExpr>(&syntax))
                name = std::get_if<NameExpr>(&ast(file).exprs[ungroup(file, call->callee).index].syntax);
            if (name && name->name)
                return members && members->enumeration && members->names.contains(name->name->symbol);
            return true;
        }

        inline RuntimeDistribution packCall(
            FileID file, DeclarationRef ref, const FunctionDecl& fn, const NormalizedCall& call,
            Deduction& deduction, DeductionMode mode, bool receiver,
            std::optional<ID> owner, std::optional<ID> trait
        ) {
            RuntimeDistribution result;
            const auto& params = fn.parameters;
            const auto& arguments = call.arguments.items;
            const auto& generic = deduction.generic;
            const auto& pattern = this->result.table[generic.signature];
            auto& table = this->result.table;
            result.slots.resize(arguments.size());
            result.actual.resize(arguments.size());
            std::vector<bool> fixed(params.items.size());
            if (receiver) fixed.front() = true;
            const auto limit = namedSuffix(arguments, params, result.slots, fixed);
            if (!limit) return result;

            const auto count = static_cast<std::size_t>(std::ranges::find_if(arguments, [](const Argument& a) { return a.name.has_value(); }) - arguments.begin());
            const auto first = static_cast<std::size_t>(receiver);
            std::vector<std::optional<std::size_t>> typePacks(params.items.size());
            for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                if (!params.items[slot].pack) continue;
                const auto element = table.valueType(pattern.parts[slot + 1]);
                const auto found = std::ranges::find(generic.parameters, element);
                if (found != generic.parameters.end() && packParameters.contains(element))
                    typePacks[slot] = static_cast<std::size_t>(found - generic.parameters.begin());
            }
            for (std::size_t i = count; i < arguments.size(); ++i) {
                if (arguments[i].useDefault && params.items[result.slots[i]].defaults.empty()) {
                    fail(arguments[i].at.source, "type.argument-default", "This parameter has no default value.");
                    return result;
                }
            }
            // Explicit auto fixes the pack to its defaults before distribution.
            // Leave an unbound pack available as a pattern for runtime deduction.
            const auto offset = deduction.types.size() - deduction.params.items.size();
            for (std::size_t slot = offset; slot < deduction.types.size(); ++slot) {
                if (!deduction.fixed[slot] || deduction.types[slot] != deferred || !deduction.params.items[slot - offset].pack) continue;
                deduction.types[slot] = defaultArgument(deduction.params, generic, deduction.types, slot, owner, trait);
                if (deduction.types[slot] == error) return result;
            }
            std::vector<ArgumentSlot> available;
            for (std::size_t slot = first; slot < *limit; ++slot) {
                const auto& param = params.items[slot];
                std::optional<std::size_t> length;
                if (typePacks[slot]) {
                    const auto& pack = table[deduction.types[*typePacks[slot]]];
                    if (pack.form == TypeForm::Pack) length = pack.parts.size();
                }
                available.push_back({param.pack, !param.defaults.empty(), length});
            }
            std::vector<bool> defaults;
            std::vector<ArgumentKind> kinds(arguments.size(), ArgumentKind::Contextual);
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                defaults.push_back(arg.useDefault);
                if (!arg.value) continue;
                if (auto actual = call.checked(i)) {
                    result.actual[i] = actual;
                    kinds[i] = ArgumentKind::Typed;
                    continue;
                }
                const auto expressionID = *arg.value;
                kinds[i] = argumentKind(file, expressionID);
                if (kinds[i] != ArgumentKind::Typed) continue;
                const auto* prefix = std::get_if<PrefixExpr>(&ast(file).exprs[ungroup(file, expressionID).index].syntax);
                const auto use = prefix && interner.text(prefix->operation) == "~" ? ExpressionUse::Consuming : ExpressionUse::Value;
                result.actual[i] = inExpansion(call.frames[i], [&] { return expression(file, expressionID, fixedType(deferred), false, use); });
                if (*result.actual[i] == error) return result;
            }
            auto known = deduction.types;
            for (std::size_t i = 0; i < known.size(); ++i)
                if (known[i] == deferred) known[i] = generic.parameters[i];
            std::vector<ID> patterns;
            patterns.reserve(params.items.size());
            for (std::size_t slot = 0; slot < params.items.size(); ++slot)
                patterns.push_back(substitute(generic, table.valueType(pattern.parts[slot + 1]), known));
            std::map<std::pair<std::size_t, ID>, bool> compatibility;
            const auto accept = [&](std::size_t slot, std::size_t argument, std::size_t element, bool started) {
                const auto& arg = arguments[argument];
                const auto& param = params.items[slot];
                if (arg.useDefault) return !started && !param.defaults.empty();
                auto want = patterns[slot];
                if (typePacks[slot] && table[want].form == TypeForm::Pack) {
                    const auto& parts = table[want].parts;
                    if (element >= parts.size()) return false;
                    want = table.valueType(parts[element]);
                }
                if (!result.actual[argument]) {
                    if (!arg.value) return false;
                    const auto known = concreteType(want);
                    if (known) {
                        if (const auto compatible = compatibleLiteral(file, *arg.value, want, false)) return *compatible;
                    }
                    const auto [entry, fresh] = compatibility.try_emplace({argument, want});
                    if (!fresh) return entry->second;
                    if (!known && kinds[argument] != ArgumentKind::GenericCall)
                        return entry->second = inExpansion(call.frames[argument], [&] { return compatibleContextualPattern(file, *arg.value, want); });
                    if (!known && table[want].form == TypeForm::Parameter) return entry->second = true;
                    entry->second = argumentTrial([&](TypeChecker& trial) {
                        return trial.inExpansion(call.frames[argument], [&] {
                            if (known) return trial.expression(file, *arg.value, fixedType(want), true,
                                param.transfer ? ExpressionUse::Consuming : ExpressionUse::Value);
                            const auto actual = trial.nestedCallType(file, *arg.value, DeductionMode::Independent);
                            if (actual == error) return error;
                            auto types = deduction.types;
                            return generic.match(trial.result.table, want, actual, types, deduction.fixed) == GenericFunction::Match::Success
                                ? want : error;
                        });
                    });
                    return entry->second;
                }
                const auto actual = *result.actual[argument];
                if (concreteType(want)) return table.accepts(want, actual, true) || table[actual].name == "^";
                if (typePacks[slot]) return true;
                auto inferredTypes = deduction.types;
                return generic.match(table, want, actual, inferredTypes, deduction.fixed) == GenericFunction::Match::Success;
            };
            const auto plan = distributePrefix(available, count, defaults, [&](std::size_t slot, std::size_t arg, std::size_t element, bool started) {
                return accept(slot + first, arg, element, started);
            });
            if (plan.result != ArgumentDistribution::Unique) {
                const auto at = count ? arguments[plan.conflict].at.source : call.arguments.at.source;
                if (plan.result == ArgumentDistribution::None && count && defaults[plan.conflict]
                    && std::ranges::none_of(available, &ArgumentSlot::optional)) {
                    fail(at, "type.argument-default", "This parameter has no default value.");
                    return result;
                }
                fail(at, plan.result == ArgumentDistribution::None ? "type.argument-distribution" : "type.argument-ambiguity",
                    plan.result == ArgumentDistribution::None ? "These arguments cannot be assigned to the parameters."
                    : "These arguments can be assigned to more than one parameter. Use a type suffix, a cast or a named argument.");
                return result;
            }
            std::vector<std::vector<std::size_t>> received(params.items.size());
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                if (i < count) result.slots[i] = plan.slots[i] + first;
                received[result.slots[i]].push_back(i);
            }
            const auto useDefaults = [&](std::size_t slot) {
                const auto& incoming = received[slot];
                return (incoming.empty() || arguments[incoming.front()].useDefault) && !params.items[slot].defaults.empty();
            };
            const auto countOf = [&](std::size_t slot) {
                return useDefaults(slot) ? params.items[slot].defaults.size() : received[slot].size();
            };
            const auto atElement = [&](std::size_t slot, std::size_t element) {
                const auto& incoming = received[slot];
                if (incoming.empty()) return call.arguments.at.source;
                return arguments[incoming[useDefaults(slot) ? 0 : element]].at.source;
            };
            // Only the lengths are shared at first. Accumulate all sources of
            // each element's type before supplying context or taking defaults.
            std::vector<std::optional<std::vector<ID>>> elements(deduction.types.size());
            for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                if (!typePacks[slot]) continue;
                const auto binding = *typePacks[slot];
                auto& types = elements[binding];
                if (!types) {
                    const auto& pack = table[deduction.types[binding]];
                    types = pack.form == TypeForm::Pack ? pack.parts : std::vector<ID>(countOf(slot), deferred);
                }
                if (types->size() != countOf(slot)) {
                    const auto at = countOf(slot) ? atElement(slot, std::min(countOf(slot) - 1, types->size())) : call.arguments.at.source;
                    fail(at, "type.pack-length", "The number of arguments must equal the number of types in the parameter pack.");
                    return result;
                }
            }
            const auto acceptElement = [&](std::size_t slot, std::size_t i, ID actual) {
                if (actual == error) return false;
                if (actual.index <= inferred.index || table[actual].name == "^") return true;
                actual = table.valueType(actual);
                const auto binding = *typePacks[slot];
                auto& element = (*elements[binding])[i];
                if (element == deferred) element = actual;
                if (table.accepts(element, actual, true)) return true;
                const auto at = useDefaults(slot) ? ast(ref.file).exprs[params.items[slot].defaults[i].index].source
                    : ast(file).exprs[arguments[received[slot][i]].value->index].source;
                fail(at, deduction.fixed[binding] ? "type.mismatch" : "type.deduction-conflict",
                    typeMismatch(table.spelling(element), table.spelling(actual)));
                return false;
            };
            const auto defaultElement = [&](ExprID expr, DeductionMode mode) {
                // Defaults are written in the callee's declaration scope.
                FunctionInstance evaluation{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, {}, {}, {}};
                evaluation.owner = owner;
                evaluation.trait = trait;
                auto* caller = std::exchange(current, &evaluation);
                auto callerScope = std::exchange(local, {});
                constantCallers.push_back({caller, currentID, &callerScope});
                for (std::size_t i = offset; i < deduction.types.size(); ++i)
                    bind(deduction.params.items[i - offset].name, fixedType(deduction.types[i]));
                const auto kind = argumentKind(ref.file, expr);
                ID actual = deferred;
                if (kind == ArgumentKind::GenericCall) actual = nestedCallType(ref.file, expr, mode);
                else if (kind == ArgumentKind::Typed || (mode != DeductionMode::Independent && kind == ArgumentKind::Quoted))
                    actual = constantExpression(ref.file, expr, fixedType(deferred), true);
                local = std::move(callerScope);
                current = caller;
                constantCallers.pop_back();
                return actual;
            };
            const auto collect = [&](bool contextual) {
                for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                    if (!typePacks[slot]) continue;
                    const auto binding = *typePacks[slot];
                    for (std::size_t i = 0; i < countOf(slot); ++i) {
                        if (contextual && (*elements[binding])[i] != deferred) continue;
                        const auto nestedMode = contextual ? DeductionMode::WithDefaults : DeductionMode::Independent;
                        if (useDefaults(slot)) {
                            if (!deduction.fixed[binding]
                                && !acceptElement(slot, i, defaultElement(params.items[slot].defaults[i], nestedMode))) return false;
                            continue;
                        }
                        const auto arg = received[slot][i];
                        auto actual = result.actual[arg].value_or(deferred);
                        if (!result.actual[arg]) {
                            const auto expr = *arguments[arg].value;
                            if (kinds[arg] == ArgumentKind::GenericCall)
                                actual = inExpansion(call.frames[arg], [&] { return nestedCallType(file, expr, nestedMode); });
                            else if (contextual && kinds[arg] == ArgumentKind::Quoted)
                                actual = inExpansion(call.frames[arg], [&] { return expression(file, expr); });
                        }
                        if (!acceptElement(slot, i, actual)) return false;
                        if (actual.index > inferred.index) result.actual[arg] = actual;
                    }
                }
                return true;
            };
            if (!collect(false) || (mode != DeductionMode::Independent && !collect(true))) return result;
            for (std::size_t binding = offset; binding < elements.size(); ++binding) {
                auto& types = elements[binding];
                if (!types) continue;
                const auto& param = deduction.params.items[binding - offset];
                if (!deduction.fixed[binding] && !param.defaults.empty()
                    && (types->empty() || std::ranges::find(*types, deferred) != types->end())
                    && mode != DeductionMode::Independent) {
                    const auto fallback = defaultArgument(deduction.params, generic, deduction.types, binding, owner, trait);
                    if (fallback == error) return result;
                    if (table[fallback].form == TypeForm::Pack) {
                        const auto& defaults = table[fallback].parts;
                        if (defaults.size() != types->size()) {
                            fail(call.arguments.at.source, "type.pack-length", "The default type pack length differs from the runtime pack length.");
                            return result;
                        }
                        for (std::size_t i = 0; i < defaults.size(); ++i)
                            if ((*types)[i] == deferred) (*types)[i] = defaults[i];
                    }
                }
                if (const auto missing = std::ranges::find(*types, deferred); missing != types->end()) {
                    if (mode != DeductionMode::Final) result.signature = deferred;
                    else {
                        const auto slot = static_cast<std::size_t>(std::ranges::find(typePacks, std::optional{binding}) - typePacks.begin());
                        fail(atElement(slot, missing - types->begin()), "type.deduction-missing", "The type of this pack element cannot be deduced.");
                    }
                    return result;
                }
                deduction.types[binding] = table.pack(*types);
                deduction.fixed[binding] = true;
            }
            auto shape = pattern;
            shape.parts.resize(1);
            shape.transfers.clear();
            for (std::size_t slot = 0; slot < params.items.size(); ++slot) {
                const auto& param = params.items[slot];
                const auto& incoming = received[slot];
                const auto written = table.valueType(pattern.parts[slot + 1]);
                if (!param.pack && !param.receiver && incoming.empty() && !useDefaults(slot)) {
                    fail(call.arguments.at.source, "type.argument-count", "The call is missing an argument.");
                    return result;
                }
                const auto count = param.pack ? countOf(slot) : 1;
                for (std::size_t i = 0; i < count; ++i) {
                    const auto index = shape.transfers.size();
                    const auto element = typePacks[slot] ? (*elements[*typePacks[slot]])[i] : written;
                    shape.parts.push_back(bindingType(element, table[pattern.parts[slot + 1]].form == TypeForm::Mutable));
                    shape.transfers.push_back(param.transfer);
                    result.parameterSlots.push_back(slot);
                    if (useDefaults(slot)) result.defaults.emplace_back(index, param.defaults[i]);
                    else if (!incoming.empty()) result.slots[incoming[i]] = index;
                }
            }
            result.signature = table.intern(std::move(shape));
            return result;
        }

        inline const ComptimeParameterList& comptimeParameters(const FunctionDecl& fn) const {
            static const ComptimeParameterList empty{};
            return fn.comptimeParameters ? *fn.comptimeParameters : empty;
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
            std::string_view receiver = {},
            const NormalizedCall* prepared = nullptr
        ) {
            if (generic.signature.index <= inferred.index) return generic.signature;
            const auto callee = ungroup(file, call.callee);
            auto shaped = generic;
            Deduction deduction{params, shaped};
            deduction.spellings.resize(deduction.types.size());
            const auto diagnostics = result.diagnostics.size();
            const auto localArguments = prepared ? std::nullopt : normalizeCall(file, call.arguments);
            const auto* normalized = prepared ? prepared : localArguments ? &*localArguments : nullptr;
            if (!normalized) return result.diagnostics.size() == diagnostics ? deferred : error;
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
            const auto* explicitList = typeArguments(file, callee);
            if (explicitList || !normalized->pieces.empty()) {
                const ComptimeArgumentList empty{call.arguments.at, {}, {}};
                const auto& list = explicitList ? *explicitList : empty;
                if (!fn.comptimeParameters) return fail(list.at.source, "type.argument-count", "This function takes no compile-time arguments.");
                const auto& method = record(file, callee);
                const auto owner = explicitOwner == deferred ? method.traitOwner : std::optional{explicitOwner};
                if (auto issue = explicitArguments(file, list, *fn.comptimeParameters, generic, types, deduction.fixed, owner,
                    method.trait, &deduction.pending, &deduction.argumentPatterns, normalized->pieces, &deduction.spellings)) return *issue;
            }

            RuntimeDistribution distribution;
            const bool packed = runtimePacks(fn.parameters);
            if (packed) {
                const auto& selection = record(file, callee);
                distribution = packCall(file, ref, fn, *normalized, deduction, mode, !receiver.empty(),
                    explicitOwner == deferred ? selection.traitOwner : std::optional{explicitOwner}, selection.trait);
                if (distribution.signature.index <= inferred.index) return distribution.signature;
                shaped.signature = distribution.signature;
            }
            else {
                if (!distribute(normalized->arguments, &fn.parameters, fn.parameters.items.size(), distribution.slots, !receiver.empty())) return error;
                distribution.actual.resize(distribution.slots.size());
            }
            auto& checkedCall = record(file, id);
            checkedCall.arguments.emplace();
            checkedCall.argumentSlots = distribution.slots;
            checkedCall.parameterSlots = distribution.parameterSlots;
            checkedCall.runtimeDefaults.clear();
            for (const auto& [slot, value] : distribution.defaults) checkedCall.runtimeDefaults.emplace(slot, value);
            const auto& patterns = result.table[shaped.signature].parts;
            for (std::size_t i = 0; i < distribution.slots.size(); ++i) {
                const auto& arg = normalized->arguments.items[i];
                if (!arg.value) continue;
                const auto slot = distribution.slots[i];
                const auto actual = normalized->checked(i);
                checkedCall.arguments->push_back({*arg.value, arg.at.source, slot, normalized->frames[i].path});
                deduction.inputs.push_back({
                    *arg.value,
                    result.table.valueType(patterns[slot + 1]),
                    actual ? ArgumentKind::Typed : argumentKind(file, *arg.value),
                    packed ? (result.table[shaped.signature].transfers[slot] ? ExpressionUse::Consuming : ExpressionUse::Value)
                        : parameterUse(&fn, slot, result.table[shaped.signature]),
                    actual ? actual : distribution.actual[i], &normalized->frames[i]
                });
            }
            const auto& selection = record(file, callee);
            const auto signature = deduceSignature(file, id, expected, deduction, mode, ownerPattern, selection.traitOwner, selection.trait);
            if (checkingDefinitions && signature != error) record(file, callee).symbolicArguments = types;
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
            if (!requirements(params, types, source, owner ? owner : selection.traitOwner, selection.trait)) return error;
            if (selection.builtin == "dispatch-pack" && selection.trait) {
                const auto trait = runtimeType(*selection.trait);
                const auto slot = packedDispatchSlot(trait, ref, runtimeType(signature), distribution.parameterSlots, source);
                auto& target = record(file, callee);
                target.type = signature;
                target.category = ValueCategory::Prvalue;
                target.dispatchSlot = slot;
                auto& checked = record(file, id);
                checked.target = ref;
                checked.receiver = receiver;
                checked.builtin = "dispatch";
                checked.dispatchSlot = slot;
                return result.table[signature].parts.front();
            }
            std::optional<std::size_t> instance;
            const auto firstNewInstance = result.instances.size();
            const auto traitReceiver = selection.traitReceiver;
            TypedExpression calleeInfo{signature};
            if (checkingDefinitions) calleeInfo.symbolicArguments = types;
            if (selection.traitOwner && selection.trait) {
                const auto concrete = runtimeType(*selection.traitOwner);
                const auto* impl = implementation(concrete, runtimeType(*selection.trait));
                if (!impl) return deferred;
                if (!requirements(params, types, source, concrete, impl->identity)) return error;
                calleeInfo.traitDeclaration = ref;
                if (!packed && traitSignature(ref, concrete, impl->identity, types, &calleeInfo) == error) return error;
                const auto method = traitMethod(concrete, *impl, ref, source, types,
                    packed ? runtimeType(signature) : deferred, distribution.parameterSlots);
                if (!method) return error;
                instance = method->instance;
                ref = method->declaration;
            }
            else instance = functionInstance(source, ref, types, runtimeType(signature), owner, distribution.parameterSlots);
            if (!instance) return error;
            calleeInfo.instance = instance;
            if (*instance >= firstNewInstance) result.instances[*instance].callSpelling = deduction.spellings;
            calleeInfo.comptimeSpelling = std::move(deduction.spellings);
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
            else if (const auto* prefix = std::get_if<PrefixExpr>(&node.syntax); prefix && interner.text(prefix->operation) == "dup")
                actual = cArgument(file, prefix->operand, expected, variadic);
            else if (variadic && literals(file).matches(id)) actual = literals(file).variadicNumber(id);
            else actual = result.table.valueType(infer(file, id, fixedType(expected), ExpressionUse::Consuming));
            if (actual != error && childDiverges(file, node.syntax)) actual = result.table.primitive("^");
            finish(file, id, actual, deferred, true);
            record(file, id).expected = expected;
            return actual;
        }

        inline ID cCall(FileID file, ExprID id, const NormalizedCall& call, DeclarationRef ref, const SemanticType& signature) {
            const auto& arguments = call.arguments.items;
            const auto count = signature.parts.size() - 1;
            const auto& at = index.cImports.origins.at({ref.file, ref.declaration.index});
            const auto problem = [&](SourceRange site, std::string code, std::string message) {
                return fail(site, std::move(code), std::move(message), {}, {{at, "C declaration"}});
            };
            if (arguments.size() < count || (!index.cImports.external(ref)->variadic && arguments.size() != count))
                return problem(call.arguments.at.source, "type.argument-count", "Wrong number of arguments for this C function.");
            auto& checked = record(file, id);
            checked.arguments.emplace();
            bool valid = true;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                if (arg.name || arg.useDefault || !arg.value)
                    return problem(arg.at.source, "type.c-argument", "A C function requires explicit positional arguments.");
                const auto expr = *arg.value;
                const auto want = i < count ? signature.parts[i + 1] : deferred;
                const auto firstDiagnostic = result.diagnostics.size();
                checked.arguments->push_back({expr, arg.at.source, i, call.frames[i].path});
                const auto actual = inExpansion(call.frames[i], [&] { return cArgument(file, expr, want, i >= count); });
                if (actual == error) {
                    const auto site = ast(file).exprs[expr.index].source;
                    for (auto n = firstDiagnostic; n < result.diagnostics.size(); ++n) {
                        auto& diagnostic = result.diagnostics[n];
                        const auto range = diagnostic.range;
                        if (range.file != site.file || range.begin < site.begin || range.end > site.end) continue;
                        if (!std::ranges::any_of(diagnostic.related, [](const auto& related) { return std::holds_alternative<CLocation>(related.location); }))
                            diagnostic.related.push_back({at, "C declaration"});
                    }
                    valid = false;
                    continue;
                }
                if (actual == deferred || result.table[actual].name == "^") continue;
                auto outer = [&](ID t) -> const SemanticType& {
                    return result.table[result.table[t].form == TypeForm::Nullable ? result.table[t].parts.front() : t];
                };
                if (i < count) {
                    if (!result.table.sameCType(actual, want)) {
                        problem(arg.at.source, "type.c-argument", typeMismatch(result.table.spelling(want), result.table.spelling(actual), "Argument type mismatch."));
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

        inline ID operatorValue(FileID file, ExprID id, const PathExpr& path, ID expected) {
            const auto& operation = *path.segment.operation;
            const auto name = interner.text(*operation.spelling);
            const auto at = operation.at.source;
            auto owner = pathOwner(file, id, path);
            if (isTraitPath(file, path, owner)) {
                const auto trait = pathTrait(file, path, owner, at);
                if (trait.index <= inferred.index) return trait;
                const auto& operators = traits.at(*result.table[trait].declaration).operators;
                for (auto ref : operators) if (operatorDecl(ref).operation.spelling == operation.spelling) {
                    record(file, id).target = ref;
                    record(file, id).traitDeclaration = ref;
                    return uncalledTraitPath(at);
                }
                return fail(at, "type.qualified-operator", "This trait has no operator with the requested name.");
            }
            if (owner.index <= inferred.index) return owner;
            std::optional<ID> trait;
            if (const auto& query = result.table[owner]; query.form == TypeForm::TraitImplementation) {
                owner = query.parts.front();
                trait = query.parts[1];
            }
            if (!concreteType(owner)) return deferred;
            const auto want = expectedClosureType(expected);
            OperatorMatch selected{};
            ID selectedSignature = deferred;
            for (std::size_t arity = 1; arity <= 2; ++arity) {
                if (want != deferred && result.table[want].parts.size() != arity + 1) continue;
                for (std::size_t receiver = 0; receiver < arity; ++receiver) {
                    auto match = trait ? lookupOperator(at, owner, name, arity, receiver, trait)
                        : OperatorMatch{ownOperator(owner, name, arity, receiver)};
                    if (!match.ref) continue;
                    if (want != deferred && result.table.valueType(result.table[want].parts[receiver + 1]) != owner) continue;
                    const auto& op = operatorDecl(*match.ref);
                    if (!op.comptimeParameters && want != deferred) {
                        const auto signature = operatorSignature(*match.ref, owner);
                        if (signature.index > inferred.index && runtimeType(signature) != runtimeType(want)) continue;
                    }
                    const auto signature = selectOperator(file, id, match, owner, receiver, {}, deferred, nullptr,
                        path.segment.arguments ? &*path.segment.arguments : nullptr, want);
                    if (signature == error) return error;
                    if (signature == deferred) continue;
                    if (selected.ref && selected.ref != match.ref)
                        return fail(at, "type.qualified-operator", "This path can name more than one operator form.");
                    selected = match;
                    selectedSignature = signature;
                }
            }
            if (!selected.ref)
                return fail(at, "type.qualified-operator", "This path has no operator with the requested signature.");
            auto& checked = record(file, id);
            checked.target = selected.ref;
            checked.instance = selected.instance;
            if (auto found = result.operatorInstances.find({selected.ref->file, selected.ref->declaration.index, owner});
                !checked.instance && found != result.operatorInstances.end()) checked.instance = found->second;
            return selectedSignature;
        }

        inline ID traitPathReceiver(FileID file, NormalizedCall& call, std::size_t slot, ExpressionUse use, ID trait) {
            const auto& arg = call.arguments.items[slot];
            if (!arg.value) return fail(arg.at.source, "type.argument-count", "Supply an argument for the receiver.");
            const auto id = *arg.value;
            // Only a bare initializer or null value gets the receiver-specific diagnostic.
            const bool needsType = requiresOperandType(file, id);
            const auto cached = call.checked(slot);
            const auto actual = cached ? *cached : inExpansion(call.frames[slot], [&] {
                return expression(file, id, needsType ? unboundOperand() : fixedType(deferred), false, use);
            });
            call.remember(slot, actual);
            if (actual == deferred && needsType)
                return fail(arg.at.source, "type.argument-type", "The receiver has no expected type. Write its type explicitly.");
            const auto owner = result.table.valueType(actual);
            if (!concreteType(owner) || !concreteType(trait)) return actual == error ? error : deferred;
            return owner;
        }

        inline ID missingTraitReceiver(SourceRange at, ID owner, ID trait) {
            const auto& shape = result.table[owner];
            const bool pointeeImplements = shape.form == TypeForm::Pointer && satisfies(runtimeType(shape.parts.front()), runtimeType(trait));
            return fail(at, "type.trait-missing",
                diagnosticCode(result.table.spelling(owner)) + " does not implement " + diagnosticCode(result.table.spelling(trait)) + ".",
                pointeeImplements ? "Dereference the pointer explicitly, as in `*p`." : "");
        }

        inline ID namedTraitCall(FileID file, ExprID callee, const PathExpr& path, ID trait, const Arguments& args,
            std::optional<NormalizedCall>& normalized) {
            const auto& name = *path.segment.name;
            const auto at = name.at.source;
            trait = pathTrait(file, path, trait, at);
            if (trait.index <= inferred.index) return trait;
            auto& checked = record(file, callee);
            if (traitMember(checked, name, deferred, trait, false) == error) return error;
            const auto& fn = std::get<FunctionDecl>(syntaxOf(*checked.traitDeclaration));
            if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                return fail(at, "type.trait-path", "This method has no receiver. Call a static method as `(Trait in Type):method()`.");
            if (path.segment.arguments && !fn.comptimeParameters)
                return fail(path.segment.arguments->at.source, "type.argument-count", "This function has no compile-time parameters.");
            const auto before = result.diagnostics.size();
            normalized = normalizeCall(file, args);
            if (!normalized) return before == result.diagnostics.size() ? deferred : error;
            const auto& items = normalized->arguments.items;
            const auto firstNamed = std::ranges::find_if(items, [](const auto& arg) { return arg.name.has_value(); });
            const auto misplaced = std::find_if(firstNamed, items.end(), [](const auto& arg) { return !arg.name; });
            if (misplaced != items.end())
                return fail(misplaced->at.source, "type.argument-style", "A positional argument cannot follow a named argument.");
            if (firstNamed == items.begin())
                return fail(args.at.source, "type.argument-count", "The call is missing an argument for the receiver.");
            const auto owner = traitPathReceiver(file, *normalized, 0, parameterUse(&fn, 0, fn.parameters.items.front().transfer), trait);
            if (owner.index <= inferred.index) return owner;
            if (!satisfies(runtimeType(owner), runtimeType(trait)))
                return missingTraitReceiver(normalized->arguments.items.front().at.source, owner, trait);
            return finish(file, callee, traitMember(checked, name, owner, trait, false), deferred, false);
        }

        struct QualifiedOperatorTrial {
            bool viable = false;
            bool receiverMatches = false;
            bool operandError = false;
            ID failure = deferred;
            std::optional<Diagnostic> diagnostic{};
        };

        inline ID qualifiedOperatorForm(FileID file, ExprID callee, const PathExpr& path, NormalizedCall& call, std::size_t receiver,
            ID owner, std::optional<ID> trait, bool direct, OperatorMatch match, std::optional<DeclarationRef> requirement,
            QualifiedOperatorTrial* trial = nullptr) {
            const auto& args = call.arguments;
            const auto& self = args.items[receiver];
            const auto* explicitArgs = path.segment.arguments ? &*path.segment.arguments : nullptr;
            const auto name = interner.text(*path.segment.operation->spelling);
            const auto at = ast(file).exprs[callee.index].source;
            const auto& param = operatorDecl(direct ? *requirement : *match.ref).parameters.items[receiver];
            const auto use = parameterUse(nullptr, receiver, param.transfer);
            if (direct) {
                record(file, callee).target = requirement;
                record(file, callee).traitDeclaration = requirement;
                owner = traitPathReceiver(file, call, receiver, use, *trait);
                if (trial) trial->operandError = call.checked(receiver) == error;
                if (owner.index <= inferred.index) return owner;
                if (!satisfies(runtimeType(owner), runtimeType(*trait))) return missingTraitReceiver(self.at.source, owner, *trait);
                if (trial) trial->receiverMatches = true;
                match = lookupOperator(at, owner, name, args.items.size(), receiver, trait);
                if (!match.ref) return fail(at, "type.qualified-operator", "This trait implementation has no matching operator form.");
            }
            else if (self.value) {
                const auto actual = inExpansion(call.frames[receiver], [&] {
                    return checkOperatorOperand(file, *self.value, call.checked(receiver), owner, use);
                });
                if (actual == error) return error;
                call.remember(receiver, actual);
                if (trial) trial->receiverMatches = true;
            }
            if (!requirement && trait && explicitArgs) requirement = match.ref;

            const auto other = receiver ? 0u : 1u;
            const auto operand = args.items.size() == 2 ? args.items[other].value : std::nullopt;
            const bool generic = operatorDecl(*match.ref).comptimeParameters.has_value();
            const auto sig = selectOperator(file, callee, match, owner, receiver, operand, call.checked(other).value_or(deferred),
                nullptr, explicitArgs, deferred, nullptr, operand ? &call.frames[other] : nullptr);
            if (sig.index <= inferred.index) return sig;
            if (operand) {
                const auto actual = inExpansion(call.frames[other], [&] {
                    if (generic) return record(file, *operand).type;
                    const auto& signature = result.table[sig];
                    return checkOperatorOperand(file, *operand, call.checked(other), signature.parts[other + 1],
                        parameterUse(nullptr, other, signature));
                });
                if (actual == error) return error;
                call.remember(other, actual);
            }

            auto& checked = record(file, callee);
            checked.target = match.ref;
            checked.traitDeclaration = requirement;
            if (direct) checked.trait = trait;
            checked.instance = match.instance;
            if (const auto instance = result.operatorInstances.find({match.ref->file, match.ref->declaration.index, owner});
                !checked.instance && instance != result.operatorInstances.end()) checked.instance = instance->second;
            return finish(file, callee, sig, deferred, false);
        }

        inline ID qualifiedOperator(FileID file, ExprID callee, const PathExpr& path, NormalizedCall& call) {
            const auto& args = call.arguments;
            const auto& operation = *path.segment.operation;
            const auto name = interner.text(*operation.spelling);
            const auto at = ast(file).exprs[callee.index].source;
            auto owner = pathOwner(file, callee, path);
            const bool direct = isTraitPath(file, path, owner);
            std::optional<ID> trait;
            if (direct) {
                trait = pathTrait(file, path, owner, operation.at.source);
                if (trait->index <= inferred.index) return *trait;
            }
            else {
                if (owner.index <= inferred.index) return owner;
                if (const auto& query = result.table[owner]; query.form == TypeForm::TraitImplementation) {
                    owner = query.parts.front();
                    trait = query.parts[1];
                }
            }
            if (!trait && name == "if" && args.items.size() == 1 && (result.table[owner].name == "bool" || result.table[owner].form == TypeForm::Nullable)) {
                if (path.segment.arguments) return fail(path.segment.arguments->at.source, "type.argument-count", "This operator has no compile-time parameters.");
                record(file, callee).builtin = "condition";
                return finish(file, callee, callableType({TypeForm::Closure, {}, {result.table.primitive("bool"), owner}, {false}}), deferred, false);
            }
            OperatorMatch matches[2]{};
            std::optional<DeclarationRef> requirements[2]{};
            std::vector<std::size_t> forms;
            for (std::size_t receiver = 0; receiver < std::min<std::size_t>(args.items.size(), 2); ++receiver) {
                if (direct) {
                    const auto& operators = traits.at(*result.table[*trait].declaration).operators;
                    requirements[receiver] = findOperator(operators, name, args.items.size(), receiver);
                    if (requirements[receiver]) forms.push_back(receiver);
                } else {
                    matches[receiver] = trait ? lookupOperator(at, owner, name, args.items.size(), receiver, trait)
                        : OperatorMatch{ownOperator(owner, name, args.items.size(), receiver)};
                    if (matches[receiver].ref) forms.push_back(receiver);
                }
            }
            const auto apply = [&](TypeChecker& checker, NormalizedCall& prepared, std::size_t slot, QualifiedOperatorTrial* trial = nullptr) {
                return checker.qualifiedOperatorForm(file, callee, path, prepared, slot, owner, trait, direct,
                    matches[slot], requirements[slot], trial);
            };
            if (forms.size() == 1) return apply(*this, call, forms.front());
            if (forms.size() == 2) {
                const OperatorOperandScope reuse{*this, args.at.source};
                for (std::size_t i = 0; i < 2; ++i) {
                    if (const auto expr = args.items[i].value) {
                        const auto actual = inExpansion(call.frames[i], [&] { return probeOperand(file, *expr); });
                        if (actual == error) return error;
                        if (actual) call.remember(i, *actual);
                    }
                }
                const auto attempt = [&](std::size_t slot) {
                    return checkingTrial([&](TypeChecker& checker) {
                        auto prepared = call;
                        QualifiedOperatorTrial outcome;
                        const auto sig = apply(checker, prepared, slot, &outcome);
                        const auto& diagnostics = checker.result.diagnostics;
                        const auto issue = std::ranges::find(diagnostics, DiagnosticSeverity::Error, &Diagnostic::severity);
                        const auto unknown = std::ranges::find_if(diagnostics, [&](const Diagnostic& diagnostic) {
                            if (diagnostic.code != "type.unknown-name") return false;
                            return std::ranges::any_of(args.items, [&](const Argument& arg) {
                                const auto range = arg.at.source;
                                return range.file == diagnostic.range.file && range.begin <= diagnostic.range.begin && diagnostic.range.end <= range.end;
                            });
                        });
                        outcome.operandError |= unknown != diagnostics.end();
                        outcome.viable = sig.index > inferred.index && issue == diagnostics.end();
                        outcome.failure = sig == error ? error : deferred;
                        if (unknown != diagnostics.end()) outcome.diagnostic = *unknown;
                        else if (issue != diagnostics.end()) outcome.diagnostic = *issue;
                        return outcome;
                    });
                };
                auto left = attempt(0);
                if (left.viable) return apply(*this, call, 0);
                auto right = attempt(1);
                if (right.viable) return apply(*this, call, 1);
                const bool preferRight = !left.operandError && (right.operandError || (!left.receiverMatches && right.receiverMatches));
                auto& failure = preferRight ? right : left;
                return failure.diagnostic ? fail(std::move(*failure.diagnostic)) : failure.failure;
            }
            if (trait) return fail(at, "type.qualified-operator", "This trait implementation has no matching operator form.");
            if (const auto* members = membersOf(owner)) {
                if (std::ranges::any_of(members->operators, [&](auto ref) { return operatorDecl(ref).operation.spelling == operation.spelling; }))
                    return fail(at, "type.qualified-operator", "This type has no matching operator form.");
                if (!members->completeBody) return deferred;
            }
            if (!concreteType(owner)) return deferred;
            return fail(operation.at.source, "resolve.type-member", "The type has no operator named " + diagnosticCode(FunctionInstance::operatorSpelling(name)) + ".");
        }

        inline ID genericMember(
            FileID file,
            ExprID id,
            const CallExpr* call,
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
            if (!call) return genericValue(file, id, ref, fn, params, pattern, expected.type, owner, explicitOwner);
            return genericCall(file, id, *call, expected, ref, fn, params, pattern, mode, owner, explicitOwner, receiver);
        }

        inline bool floatingType(ID type) const {
            const auto& shape = result.table[type];
            return shape.form == TypeForm::Primitive && (shape.name == "f32" || shape.name == "f64");
        }

        inline ID floatBitsType(ID type) {
            return result.table.primitive(result.table[type].name == "f32" ? "u32" : "u64");
        }

        inline ID floatBitCall(FileID file, ExprID id, const NormalizedCall& call, const TypedExpression& callee,
            const MemberExpr* member) {
            const auto& types = result.table[callee.type].parts;
            auto& checked = record(file, id);
            const auto& args = call.arguments;
            if (!call.pieces.empty() || args.items.size() != (member ? 0 : 1))
                return fail(args.at.source, "type.argument-count", member ? "`toBits` takes no arguments after its receiver." : "This bit conversion takes one argument.");
            if (member) {
                if (!member->dereference) {
                    const auto& receiver = record(file, member->operand);
                    checked.constantBits = receiver.constantBits;
                    checked.unevaluatedConstant = receiver.unevaluatedConstant;
                }
            }
            else {
                const auto& arg = args.items.front();
                const auto name = callee.builtin == "fromBits" ? "bits" : "self";
                if (arg.name && interner.text(arg.name->symbol) != name)
                    return fail(arg.name->at.source, "type.argument-name", "Unknown parameter " + diagnosticCode(interner.text(arg.name->symbol)) + ".");
                if (!arg.value) return fail(arg.at.source, "type.argument-count", "This parameter has no default argument.");
                if (inExpansion(call.frames.front(), [&] {
                    const auto actual = expression(file, *arg.value, fixedType(types[1]), true);
                    const auto& operand = record(file, *arg.value);
                    checked.constantBits = operand.constantBits;
                    checked.unevaluatedConstant = operand.unevaluatedConstant;
                    return actual;
                }) == error) return error;
                checked.arguments = std::vector<TypedArgument>{{*arg.value, arg.at.source, 0, call.frames.front().path}};
            }
            checked.builtin = callee.builtin;
            return types.front();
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
                    if (!members || !members->enumeration) return fail(path->segment.name->at.source, "type.enum-reflection", "`tag_of` requires a tagged enum.");
                    if (!result.enums.contains(owner)) for (auto ref : members->blocks)
                        checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), owner);
                    if (!result.enums.contains(owner)) return deferred;
                    const auto& layout = result.enums.at(owner);
                    if (result.table[layout.tag].name == "void") return fail(path->segment.name->at.source, "type.enum-reflection", "This enum has no tag.");
                    if (call.arguments.items.size() != 1 || !call.arguments.items.front().value)
                        return fail(call.arguments.at.source, "type.argument-count", "`tag_of` takes one enum value.");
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
                        return fail(call.arguments.at.source, "type.argument-count", "`Wrapping` takes one expression.");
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
                if (current) local.expressionPatterns[patternSite(file, id.index)] = expressionPattern(file, calleeID);
                return *constructed;
            }
            const FunctionDecl* function = nullptr;
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                if (const auto* fn = std::get_if<FunctionDecl>(&decl)) {
                    if (!fn->parameters.errors.empty()) return error;
                    const auto generic = generics.find({ref->file, ref->declaration.index});
                    if (generic != generics.end() && !owners.contains({ref->file, ref->declaration.index})) return genericCall(file, id, call, expected, *ref, *fn, comptimeParameters(*fn), generic->second, mode);
                    if (auto it = owners.find({ref->file, ref->declaration.index}); it != owners.end() && (fn->comptimeParameters || runtimePacks(fn->parameters) || typeParameters.contains(it->second))) {
                        const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax);
                        if (!path) return deferred;
                        if (entry->name && !memberVisible(index.members.at(it->second), *entry->name, entry->range))
                            return fail(entry->range, "type.private-field", "This member is private here.");
                        return genericMember(file, id, &call, expected, *ref, *fn, it->second, typeArgument(file, path->base), mode);
                    }
                    if (!fn->comptimeParameters && typeArguments(file, calleeID))
                        return fail(ast(file).exprs[calleeID.index].source, "type.argument-count", "This function has no compile-time parameters.");
                    function = fn;
                }
            }
            const auto& syntax = ast(file).exprs[calleeID.index].syntax;
            const auto* path = std::get_if<PathExpr>(&syntax);
            std::optional<NormalizedCall> normalized;
            ID callee;
            if (path && path->segment.operation && path->segment.operation->spelling) {
                const auto before = result.diagnostics.size();
                normalized = normalizeCall(file, call.arguments);
                if (!normalized) return before == result.diagnostics.size() ? deferred : error;
                callee = qualifiedOperator(file, calleeID, *path, *normalized);
                if (call.callee != calleeID) record(file, call.callee) = record(file, calleeID);
            }
            else if (path && path->segment.name && entry && entry->target.kind == "type-dependent"
                && isTraitPath(file, *path, pathOwner(file, calleeID, *path))) {
                callee = namedTraitCall(file, calleeID, *path, pathOwner(file, calleeID, *path), call.arguments, normalized);
                if (call.callee != calleeID) record(file, call.callee) = record(file, calleeID);
            }
            else callee = expression(file, call.callee, fixedType(deferred), false, ExpressionUse::Callee);
            if (path && path->segment.name && !identity(entry) && record(file, calleeID).target && !record(file, calleeID).trait) {
                const auto ref = *record(file, calleeID).target;
                const auto* fn = std::get_if<FunctionDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                if (fn && (fn->comptimeParameters || runtimePacks(fn->parameters))) {
                    const auto owner = pathOwner(file, calleeID, *path);
                    if (const auto site = result.table[owner].declaration)
                        return genericMember(file, id, &call, expected, ref, *fn, *site, owner, mode);
                }
            }
            if (callee == deferred) {
                const auto& selected = record(file, calleeID);
                const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[calleeID.index].syntax);
                if (selected.traitOwner && selected.trait && selected.target) {
                    const auto ref = *selected.target;
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
                    auto pattern = methodPattern(ref);
                    if (!pattern) return deferred;
                    pattern->signature = traitSignature(ref, *selected.traitOwner, *selected.trait, pattern->parameters);
                    const ComptimeParameterList empty{};
                    return genericCall(file, id, call, expected, ref, fn, fn.comptimeParameters ? *fn.comptimeParameters : empty,
                        *pattern, mode, {}, deferred, selected.receiver, normalized ? &*normalized : nullptr);
                }
                if (member && selected.target && !selected.receiver.empty()) {
                    const auto ref = *selected.target;
                    const auto& fn = std::get<FunctionDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                    if (fn.comptimeParameters || runtimePacks(fn.parameters)) {
                        auto owner = record(file, member->operand).type;
                        if (member->dereference) owner = result.table.valueType(result.table[owner].parts.front());
                        if (const auto site = result.table[owner].declaration)
                            return genericMember(file, id, &call, expected, ref, fn, *site, owner, mode, selected.receiver);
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
                if (!normalized) for (const auto& arg : call.arguments.items)
                    if (arg.value && std::holds_alternative<CallExpr>(ast(file).exprs[arg.value->index].syntax)) expression(file, *arg.value);
                return callee;
            }
            const auto& shape = result.table[callee];
            if (shape.form == TypeForm::Iterator) {
                if (!call.arguments.items.empty()) return fail(call.arguments.at.source, "type.argument-count", "An iterator is resumed without arguments.");
                record(file, id).builtin = "iterator-resume";
                return result.table[shape.parts.back()].name == "^" ? shape.parts.front()
                    : iteratorStep(ast(file).exprs[id.index].source, shape.parts.front(), shape.parts.back());
            }
            if (shape.name == "^") return callee;
            if (shape.form != TypeForm::Function && shape.form != TypeForm::Closure)
                return fail(ast(file).exprs[call.callee.index].source, "type.not-callable", "A value of type " + diagnosticCode(result.table.spelling(callee)) + " cannot be called.");
            const auto diagnostics = result.diagnostics.size();
            if (!normalized) normalized = normalizeCall(file, call.arguments);
            if (!normalized) return result.diagnostics.size() == diagnostics ? deferred : error;
            const auto& selected = record(file, calleeID);
            if (selected.builtin == "fromBits" || selected.builtin == "toBits")
                return floatBitCall(file, id, *normalized, selected, std::get_if<MemberExpr>(&syntax));
            if (!normalized->pieces.empty())
                return fail(normalized->pieces.front().source, "type.argument-count", "This callable takes no compile-time arguments for the formatted string.");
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
                        return cCall(file, id, *normalized, *checked.target, shape);
                }
            }
            const bool bound = function && !checked.receiver.empty();
            if (function && !bound && !function->parameters.items.empty() && function->parameters.items.front().receiver) {
                const auto& self = function->parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            if (!distribute(normalized->arguments, function ? &function->parameters : nullptr, shape.parts.size() - 1, slots, bound)) return error;
            checked.argumentSlots = slots;
            checked.arguments.emplace();
            const auto signature = current ? expressionPattern(file, calleeID) : callee;
            const auto& patterns = result.table[signature].parts;
            const bool knownSignature = result.table[signature].form == shape.form && patterns.size() == shape.parts.size();
            if (signature != callee) local.expressionPatterns[patternSite(file, id.index)] = knownSignature ? patterns.front() : inferred;
            bool argumentsOK = true;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                const auto& arg = normalized->arguments.items[i];
                if (const auto value = arg.value) {
                    checked.arguments->push_back({*value, arg.at.source, slots[i], normalized->frames[i].path});
                    const auto slot = slots[i] + 1;
                    const auto pattern = knownSignature ? patterns[slot] : inferred;
                    if (inExpansion(normalized->frames[i], [&] {
                        if (const auto actual = normalized->checked(i)) {
                            const auto& valueInfo = record(file, *value);
                            const auto want = result.table.valueType(shape.parts[slot]);
                            if (valueInfo.type == *actual && valueInfo.expected == want) return *actual;
                            return finish(file, *value, *actual, want, true);
                        }
                        return expression(file, *value, {shape.parts[slot], pattern}, true, parameterUse(function, slots[i], shape));
                    }) == error) argumentsOK = false;
                }
            }
            return argumentsOK ? shape.parts.front() : error;
        }

        inline Expected destructuredField(Expected owner, const NameIndex::TypeMembers& members, const SpelledName& field) {
            const auto found = members.names.find(field.symbol);
            if (found == members.names.end() && !members.completeBody) return fixedType(deferred);
            const auto spelling = std::string(interner.text(field.symbol));
            if (found == members.names.end() || found->second.kind != "field")
                return fixedType(fail(field.at.source, "type.destructuring-field", "The source type has no field named " + diagnosticCode(spelling) + "."));
            if (!memberVisible(members, field.symbol, field.at.source))
                return fixedType(fail(field.at.source, "type.private-field", "Field " + diagnosticCode(spelling) + " is private here."));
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
                    const auto typed = expression(file, *value, frame.expected.type == inferred ? fixedType(deferred) : frame.expected);
                    const auto actual = convertedType(file, *value, typed);
                    controls[n - 1].value = frame.value == deferred ? actual : commonResult(at, frame.value, actual, frame.expected.type);
                    controls[n - 1].values.push_back(*value);
                }
                if (reachable) {
                    if (continuing) controls[n - 1].continues = true;
                    else controls[n - 1].exits = true;
                }
                if (operatorOperandRange && (value || reachable)) {
                    const auto* expr = std::get_if<ExprID>(&frame.target.node);
                    operandExits.push_back(expr ? ast(file).exprs[expr->index].source : ast(file).stmts[std::get<StmtID>(frame.target.node).index].source);
                }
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

        inline std::vector<std::optional<GenericBodyChecks::WrittenType>> definitionArgumentTypes(
            FileID file, ExprID callee, const Arguments& args, TypeChecker& evaluation
        ) {
            const auto* ref = identity(use(file, callee));
            if (!ref || index.cImports.external(*ref) || owners.contains({ref->file, ref->declaration.index})
                || typeArguments(file, callee)) return {};
            const auto* fn = std::get_if<FunctionDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
            if (!fn || fn->comptimeParameters || !fn->parameters.errors.empty()) return {};
            if (std::ranges::any_of(fn->parameters.items, [](const auto& param) { return param.receiver || param.pack; })
                || std::ranges::any_of(args.items, &Argument::expansion)) return {};
            std::vector<std::size_t> slots;
            const bool distributed = evaluation.distribute(args, &fn->parameters, fn->parameters.items.size(), slots);
            evaluation.result.diagnostics.clear();
            if (!distributed) return {};
            std::vector<std::optional<GenericBodyChecks::WrittenType>> types;
            for (const auto slot : slots) {
                const auto& parameter = fn->parameters.items[slot];
                types.push_back(parameter.type ? std::optional{GenericBodyChecks::WrittenType{ref->file, *parameter.type}} : std::nullopt);
            }
            return types;
        }

        inline ID canonicalDefinitionType(ID id, std::map<ID, ID>& checked) {
            if (id.index <= inferred.index) return id;
            if (const auto known = checked.find(id); known != checked.end()) return known->second;
            auto shape = result.table[id];
            // A direct length parameter retains its binding identity even if
            // substitution must later reevaluate the source of its use.
            if (shape.lengthParameter) shape.lengthExpression.reset();
            if (shape.form == TypeForm::PackElement) shape.packIndexSource.reset();
            for (auto& part : shape.parts) part = canonicalDefinitionType(part, checked);
            for (auto& capture : shape.captures) capture = canonicalDefinitionType(capture, checked);
            const auto canonical = result.table.intern(std::move(shape));
            checked.emplace(id, canonical);
            return canonical;
        }

        inline bool equivalentDefinitionTypes(FileID file, TypeID left, TypeID right) {
            const auto diagnostics = result.diagnostics.size();
            bool same = false;
            try {
                auto a = result.table.valueType(type(file, left));
                auto b = result.table.valueType(type(file, right));
                if (a != b) {
                    std::map<ID, ID> checked;
                    a = canonicalDefinitionType(a, checked);
                    b = canonicalDefinitionType(b, checked);
                }
                same = a == b && a.index > inferred.index && (concreteType(a)
                    || (!hasTypeArgument(a, deferred) && !hasTypeArgument(a, error) && !hasTypeArgument(a, inferred)));
            } catch (const InstantiationLimit&) {
                // The declaration's own pass reports its instantiation limit.
            }
            const bool valid = result.diagnostics.size() == diagnostics;
            result.diagnostics.resize(diagnostics);
            return same && valid;
        }

        inline void prepareDefinitionEvaluation(FileID file) {
            if (result.files.contains(file)) return;
            result.files[file].expressions.resize(ast(file).exprs.size());
            literalSubtrees[file].resize(ast(file).exprs.size());
        }

        // Only send substitution-independent inputs to the same constant
        // evaluator used by ordinary conditions. Its typed records stay private.
        inline bool definitionConditionInput(FileID file, ExprID id, TypeChecker& evaluation) {
            const auto& syntax = ast(file).exprs[ungroup(file, id).index].syntax;
            auto eligible = [&](ExprID operand) { return definitionConditionInput(file, operand, evaluation); };
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax))
                return literal->tokenKind == TokenKind::Integer || literal->tokenKind == TokenKind::Float;
            if (const auto* op = std::get_if<PrefixExpr>(&syntax)) {
                const auto operation = interner.text(op->operation);
                return (operation == "!" || operation == "+" || operation == "-") && eligible(op->operand);
            }
            if (const auto* op = std::get_if<BinaryExpr>(&syntax)) return eligible(op->left) && eligible(op->right);
            if (const auto* op = std::get_if<ComparisonExpr>(&syntax)) {
                const auto* left = std::get_if<ExprID>(&op->left);
                const auto* right = std::get_if<ExprID>(&op->right);
                return left && right && eligible(*left) && eligible(*right);
            }
            if (!std::holds_alternative<NameExpr>(syntax)) return false;
            const auto* entry = use(file, ungroup(file, id));
            if (!entry) return false;
            if (entry->target.kind == "literal") return true;
            const auto* ref = identity(entry);
            if (!ref || (entry->target.binding && exposures.contains({ref->file, entry->target.binding->begin}))) return false;
            const Key key{ref->file, ref->declaration.index, ref->declarator};
            const auto known = result.globalConstants.find(key);
            if (known == result.globalConstants.end()) return false;
            const auto& value = result.table[known->second];
            if (value.parts.empty() || !value.bits || result.table[value.parts.front()].name != "bool") return false;
            const auto declared = global.declared.find(key);
            if (declared == global.declared.end() || result.table[declared->second].name != "bool") return false;
            const auto& variable = std::get<VariableDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
            const auto init = variable.declarators[ref->declarator].initializer;
            evaluation.prepareDefinitionEvaluation(ref->file);
            const auto boolean = evaluation.result.table.primitive("bool");
            evaluation.global.declared.emplace(key, boolean);
            evaluation.global.initialized.insert(key);
            evaluation.record(ref->file, init).type = boolean;
            evaluation.setConstant(ref->file, init, evaluation.result.table.valueArgument(boolean, value.bits.value()));
            return true;
        }

        inline void warnDiscarded(FileID file, BodySyntax body, bool condition) {
            // GenericBodyChecks owns definition-level warnings for generic code.
            if (!reachable || validatingDefault() || (current && current->contains(bodyRange(file, body)))) return;
            if (auto warning = unreachableBranch(ast(file), body, condition);
                warning && unreachableWarnings.emplace(file, warning->range.begin).second)
                discardedWarnings.push_back(std::move(*warning));
        }

        struct BranchChoice {
            std::optional<bool> known;
            bool pending = false;
        };

        inline BranchChoice chooseBranch(FileID file, SourceRange at, const ConditionHead& head, BodySyntax yes, std::optional<BodySyntax> no) {
            conditionHead(file, head);
            const auto known = canSelectCompileTimeBranch(head, runtimeElseIf == Site{file, at.begin})
                ? knownCondition(file, head.condition) : std::nullopt;
            // A default body can depend on the implementation even without
            // generic parameters. Neither arm has been selected at this point.
            if (!known && validatingDefault() && pendingConstant(file, head.condition)) return {{}, true};
            record(file, head.condition).compileTimeBranch = known;
            markBranch(bodyRange(file, yes), !known || *known);
            if (no) markBranch(bodyRange(file, *no), !known || !*known);
            if (known == false) warnDiscarded(file, yes, false);
            if (known == true && no) warnDiscarded(file, *no, true);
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
            record(file, head.condition).unwrapBindingPayload = success.type;
            const auto binding = want == inferred ? success : Expected{declared, writtenPattern(file, *head.type, declared)};
            bind(head.name, bindingType(binding, writtenMutableType(file, *head.type)));
        }

        inline TypedStatement& statementRecord(FileID file, StmtID id) {
            const auto at = ast(file).stmts[id.index].source;
            if (auto* expansion = activeExpansion(at)) return expansion->statements[id.index];
            return current && current->contains(at) ? current->statements[id.index] : result.files.at(file).statements[id.index];
        }

        inline std::optional<bool> packLoop(FileID file, StmtID id, const ForStmt& loop, const IteratorFor& head, ID returns) {
            auto iterable = ungroup(file, head.iterable);
            const auto& syntax = ast(file).exprs[iterable.index].syntax;
            const auto* postfix = std::get_if<PostfixExpr>(&syntax);
            const auto* prefix = std::get_if<PrefixExpr>(&syntax);
            const bool grant = postfix && interner.text(postfix->operation) == "!";
            const bool consume = prefix && interner.text(prefix->operation) == "~";
            if (grant) iterable = ungroup(file, postfix->operand);
            if (consume) iterable = ungroup(file, prefix->operand);
            const auto* name = use(file, iterable);
            if (!name || name->target.kind != "pack" || !name->target.binding) return {};
            const auto pack = packBinding(name);
            if (result.table[pack].form != TypeForm::Pack) {
                if (selectedPackElement(*name)) return {};
                return true;
            }
            const auto at = ast(file).stmts[id.index].source;
            const Site site{name->target.binding->file, name->target.binding->begin};
            const bool runtime = runtimePackBindings.contains(site);
            const auto& elements = result.table[pack].parts;
            const bool mut = head.type && writtenMutableType(file, *head.type);
            if (consume || (mut && (!runtime || !grant))) {
                fail(head.at.source, "type.pack-iteration", consume ? "A loop cannot consume a parameter pack."
                    : runtime ? "A mutable view requires mutable access to the pack." : "A compile-time loop variable cannot be mutable.");
                return true;
            }
            auto& checked = statementRecord(file, id);
            checked.packIterations = elements.size();
            checked.runtimePack = runtime;
            const auto want = head.type ? result.table.valueType(type(file, *head.type)) : deferred;
            controls.push_back({ControlKind::Loop, loop.label, {id}});
            bool reachesNext = true;
            const bool entry = reachable;
            for (std::size_t i = 0; i < elements.size(); ++i) {
                auto frame = expansionContext();
                frame.path.emplace_back(at.begin, i);
                const auto element = elements[i];
                auto savedScope = local;
                reachable = entry && reachesNext;
                const bool end = inExpansion(frame, [&] {
                    if (runtime) {
                        if (mut && result.table[element].form != TypeForm::Mutable)
                            fail(head.at.source, "type.pack-iteration", "This pack does not provide mutable views.");
                        if (!result.table.accepts(want, element, true)) fail(head.at.source, "type.pack-iteration", "This pack element does not have the declared loop variable type.");
                    }
                    bind(head.name, fixedType(runtime ? bindingType(element, mut) : element));
                    return statement(file, loop.body, returns);
                });
                local = std::move(savedScope);
                reachesNext = reachesNext && (end || controls.back().continues);
                controls.back().continues = false;
            }
            const bool exits = controls.back().exits;
            controls.pop_back();
            reachable = entry;
            return reachesNext || exits;
        }

        inline bool statement(FileID file, StmtID id, ID returns, bool* specializedExit = nullptr) {
            bool specialized = false;
            const bool normal = checkStatement(file, id, returns, specialized);
            statementRecord(file, id).type = result.table.primitive(normal ? "void" : "^");
            if (specializedExit) *specializedExit = !normal && specialized;
            return normal;
        }

        inline bool checkStatement(FileID file, StmtID id, ID returns, bool& specialized) {
            const auto& node = ast(file).stmts[id.index];
            const auto& syntax = node.syntax;
            if (const auto* block = std::get_if<BlockStmt>(&syntax)) {
                const bool entry = reachable;
                if (reachable && block->hole) mayReturn = true;
                bool normal = !block->hole;
                bool warn = entry && normal && !validatingDefault();
                for (auto item : block->statements) {
                    reachable = entry && normal;
                    if (warn && !normal && !specialized) {
                        const auto first = ast(file).stmts[item.index].source;
                        const auto last = ast(file).stmts[block->statements.back().index].source;
                        if (last.end > first.begin && unreachableWarnings.emplace(file, first.begin).second)
                            result.diagnostics.push_back({"flow.unreachable", "Unreachable code.", {file, first.begin, last.end}, {}, DiagnosticSeverity::Warning});
                        warn = false;
                    }
                    bool depends = false;
                    if (!statement(file, item, returns, &depends)) {
                        if (normal || specialized) specialized = depends;
                        normal = false;
                    }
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
            else if (const auto* suspend = std::get_if<YieldStmt>(&syntax)) {
                if (!yielding) {
                    fail(node.source, "type.yield-context", "A yield statement is only valid in a generator function.");
                    if (suspend->value) expression(file, *suspend->value);
                } else if (suspend->value) {
                    const auto value = expression(file, *suspend->value, *yielding);
                    return result.table[value].name != "^";
                } else if (yielding->type.index > inferred.index && result.table[yielding->type].name != "void") {
                    fail(node.source, "type.yield-value", "A yield value of type " + diagnosticCode(result.table.spelling(yielding->type)) + " is required.");
                }
            }
            else if (const auto* ret = std::get_if<ReturnStmt>(&syntax)) {
                if (operatorOperandRange) operandExits.emplace_back();
                if (result.table[returns].name == "^") {
                    if (!ret->value || result.table[expression(file, *ret->value)].name != "^")
                        fail(node.source, "type.noreturn", "A function returning `^` cannot return.");
                }
                else if (ret->value) {
                    const auto type = expression(file, *ret->value, {returns, returnPattern});
                    if (reachable && result.table[type].name != "^") mayReturn = true;
                }
                else if (returns != deferred && returns != error && result.table[returns].name != "void")
                    fail(node.source, "type.return-value", "A return value of type " + diagnosticCode(result.table.spelling(returns)) + " is required.");
                else if (reachable) mayReturn = true;
                return false;
            }
            else if (const auto* body = std::get_if<ExpressionBodyStmt>(&syntax)) {
                const auto type = expression(file, body->expression, {returns, returnPattern});
                if (reachable && result.table[type].name != "^") mayReturn = true;
                return false;
            }
            else if (const auto* stmt = std::get_if<ExpressionStmt>(&syntax))
                return result.table[expression(file, stmt->expression, fixedType(deferred), false, ExpressionUse::Discarded)].name != "^";
            else if (const auto* branch = std::get_if<IfStmt>(&syntax)) {
                const auto [known, pending] = chooseBranch(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                if (pending) return false;
                controls.push_back({ControlKind::Statement, branch->label, {id}});
                bool yesDepends = false, noDepends = false;
                const bool yes = (!known || *known) && statement(file, branch->thenBranch, returns, &yesDepends);
                const auto saved = runtimeElseIf;
                if (!known && branch->otherwise) runtimeElseIf = Site{file, bodyRange(file, *branch->otherwise).begin};
                const bool no = (!known || !*known) && (!branch->otherwise || statement(file, *branch->otherwise, returns, &noDepends));
                runtimeElseIf = saved;
                const bool exits = controls.back().exits;
                controls.pop_back();
                // A fallback after a compile-time guard can still run for a
                // different type or trait implementation. A literal is invariant.
                specialized = yesDepends || noDepends;
                if (known && current && current->contains(node.source)) {
                    const auto* guard = use(file, ungroup(file, branch->head.condition));
                    if (!guard || guard->target.kind != "literal") specialized = true;
                }
                return result.table[record(file, branch->head.condition).type].name != "^" && (yes || no || exits);
            }
            else if (const auto* loop = std::get_if<ForStmt>(&syntax)) {
                // The condition or a reachable break can depend on the instance.
                // Only GenericBodyChecks may diagnose its unreachable tail.
                specialized = current && current->contains(node.source);
                if (loop->head) if (const auto* iterator = std::get_if<IteratorFor>(&*loop->head))
                    if (const auto unrolled = packLoop(file, id, *loop, *iterator, returns)) return *unrolled;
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
                        if (enters && bits && !*bits) warnDiscarded(file, loop->body, false);
                        canFinish = enters && (!bits || !*bits);
                        enters &= !bits || *bits;
                        reachable = entry && enters;
                        if (c->step) expression(file, *c->step);
                    }
                    else if (const auto* head = std::get_if<ConditionHead>(&*loop->head)) {
                        conditionHead(file, *head);
                        const auto value = record(file, head->condition).type;
                        const auto bits = !head->type && result.table[value].name == "bool"
                            ? record(file, head->condition).constantBits : std::nullopt;
                        enters = result.table[value].name != "^";
                        if (enters && bits == false) warnDiscarded(file, loop->body, false);
                        canFinish = enters && bits != true;
                        enters &= bits != false;
                    }
                    else if (const auto* iterator = std::get_if<IteratorFor>(&*loop->head)) {
                        const bool mut = iterator->type && writtenMutableType(file, *iterator->type);
                        const auto binding = iterator->type ? type(file, *iterator->type) : inferred;
                        const auto bound = result.table.valueType(binding);
                        const auto iterable = ungroup(file, iterator->iterable);
                        const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[iterable.index].syntax);
                        ID source = deferred;
                        if (range && range->first && range->last) {
                            const auto hint = bound != inferred ? bound : deferred;
                            if (iterator->name && hint == deferred && literals(file).matches(*range->first) && literals(file).matches(*range->last))
                                fail(node.source, "type.iteration-type", "Give the loop variable a type to determine the range bounds.");
                            const auto form = range->inclusive ? TypeForm::InclusiveRange : TypeForm::Range;
                            source = expression(file, iterator->iterable, fixedType(hint == deferred ? deferred : result.table.wrap(form, hint)));
                        } else source = expression(file, iterator->iterable);
                        const auto iter = iteratorType(file, iterator->iterable, source, mut);
                        loopBinding(file, id, *iterator, source, iter, binding, mut);
                        if (result.table[iter].form == TypeForm::Iterator) canFinish = result.table[result.table[iter].parts.back()].name != "^";
                        else if (result.table[iter].name == "^") enters = canFinish = false;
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

        inline bool validateMemberAlias(ID owner, FileID file, TypeID id) {
            const auto at = ast(file).types[id.index].source;
            if (result.table[owner].parts.empty() || !concreteType(owner) || !usesTypeAlias(at)) return true;
            FunctionInstance evaluation{at, {}, {}, {}, {}};
            evaluation.owner = owner;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            const auto value = type(file, id);
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            return value != error;
        }

        inline void checkLayout(ID value, std::set<ID>& inspected, std::set<ID>& visiting) {
            const auto* members = membersOf(value);
            if (!members || !members->completeBody || inspected.contains(value)) return;
            visiting.insert(value);
            const auto inspect = [&](this const auto& self, ID child, SourceRange at) -> void {
                child = result.table.valueType(child);
                const auto& shape = result.table[child];
                if (shape.form == TypeForm::Array) {
                    if (shape.length != 0) self(shape.parts.front(), at);
                    return;
                }
                if (shape.form == TypeForm::Closure) {
                    for (auto capture : shape.captures) self(capture, at);
                    return;
                }
                if (shape.form != TypeForm::Nominal || rejectedTypes.contains(child)) return;
                if (std::ranges::any_of(visiting, [&](ID parent) {
                    return parent == child || (shape.declaration == result.table[parent].declaration && !hasTypeArgument(parent, child));
                })) {
                    fail(at, "type.recursive-layout", "This field, payload or capture would make the value contain itself.");
                    return;
                }
                checkLayout(child, inspected, visiting);
            };
            std::set<std::size_t> fieldNames;
            for (auto field : members->fields) {
                const auto& item = fieldBinding(field);
                if (result.table[value].parts.empty() && item.name && !fieldNames.insert(item.name->symbol.index).second)
                    fail(item.name->at.source, "type.duplicate-field", "This field name is already declared.");
                const auto id = std::get<FieldDecl>(syntaxOf(field)).type;
                if (validateMemberAlias(value, field.file, id))
                    inspect(specializeType(value, declarationType(field), item.at.source), item.at.source);
            }
            if (members->enumeration) for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                const auto ref = *identityOf(target);
                const auto& variant = variantItem(ref);
                if (variant.payload && validateMemberAlias(value, ref.file, *variant.payload))
                    inspect(specializeType(value, type(ref.file, *variant.payload), variant.at.source), variant.at.source);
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
                if (decl.tagType) fail(ast(file).types[decl.tagType->index].source, "type.enum-tag", "An enum tag must be unsigned or `void`.");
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
                if (item->payload) layout.payloadTypes[{file, item->payload->index}] = specializeType(enumType, type(file, *item->payload), item->at.source);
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

        struct GeneratorType {
            Expected returned;
            std::optional<Expected> yielded;
        };

        inline void generatorParameters(const Parameters& parameters) {
            for (const auto& parameter : parameters.items)
                if (!parameter.receiver && !parameter.transfer)
                    fail(parameter.at.source, "type.generator-parameter", "A generator parameter must use a void contract.");
        }

        inline GeneratorType generatorType(FileID file, StmtID body, Expected output, const Parameters& parameters) {
            const auto& iter = result.table[output.type];
            if (iter.form != TypeForm::Iterator || !hasSourceYield(ast(file), body)) return {output, {}};
            generatorParameters(parameters);
            const auto& pattern = result.table[output.pattern];
            const auto& parts = pattern.form == TypeForm::Iterator ? pattern.parts : iter.parts;
            return {{iter.parts.back(), parts.back()}, Expected{iter.parts.front(), parts.front()}};
        }

        inline void functionBody(FileID file, const FunctionDecl& fn, ID callable, bool entryPoint = false) {
            auto parts = result.table[callable].parts;
            if (parts.empty()) {
                parts.push_back(type(file, fn.result));
                for (const auto& p : fn.parameters.items) parts.push_back(p.type ? type(file, *p.type) : deferred);
            }
            callableBody(file, fn, parts, entryPoint);
        }

        inline bool usesTypeAlias(SourceRange at) const {
            const auto uses = aliasUses.find(at.file);
            if (uses == aliasUses.end()) return false;
            const auto first = std::ranges::lower_bound(uses->second, at.begin);
            return first != uses->second.end() && *first < at.end;
        }

        inline bool validateSpecializedAlias(FileID file, TypeID id) {
            const auto at = ast(file).types[id.index].source;
            return !current || !current->contains(at) || !usesTypeAlias(at) || type(file, id) != error;
        }

        template<typename Callable>
        inline void callableBody(FileID file, const Callable& fn, const std::vector<ID>& parts, bool entryPoint = false) {
            // Deduction matches the expanded type. Once the arguments are
            // known, also check requirements attached to the written aliases.
            const std::optional<TypeID> output = fn.result;
            if (output && !validateSpecializedAlias(file, *output)) return;
            for (const auto& param : fn.parameters.items)
                if (param.type && !validateSpecializedAlias(file, *param.type)) return;
            const bool packed = current && runtimePacks(fn.parameters);
            for (std::size_t i = 0; i < fn.parameters.items.size(); ++i) {
                const auto& param = fn.parameters.items[i];
                const bool mut = mutableParameter(file, param);
                std::vector<ID> elements;
                if (packed) {
                    for (std::size_t j = 0; j < current->parameterSlots.size(); ++j)
                        if (current->parameterSlots[j] == i) elements.push_back(bindingType(parts[j + 1], mut));
                }
                else if (i + 1 < parts.size()) elements.push_back(bindingType(parts[i + 1], mut));
                if (param.pack) {
                    if (param.name) runtimePackBindings.emplace(file, param.name->at.source.begin);
                    bind(param.name, fixedType(result.table.pack(std::move(elements))));
                    if (packed && !param.defaults.empty()) {
                        std::size_t element = 0;
                        for (std::size_t j = 0; j < current->parameterSlots.size(); ++j) {
                            if (current->parameterSlots[j] != i) continue;
                            if (element < param.defaults.size())
                                checkDefault(file, param.defaults[element], fixedType(result.table.valueType(parts[j + 1])));
                            ++element;
                        }
                    }
                    continue;
                }
                if (elements.size() != 1) continue;
                const auto binding = elements.front();
                const auto pattern = param.type ? writtenPattern(file, *param.type, binding) : ownerPattern(binding);
                bind(param.name, {binding, bindingType(pattern, mut)});
                for (auto value : param.defaults) checkDefault(file, value, {binding, pattern});
            }
            if (fn.body) {
                const auto pattern = output ? writtenPattern(file, *output, parts.front()) : parts.front();
                const auto generator = generatorType(file, *fn.body, {parts.front(), pattern}, fn.parameters);
                const auto savedYield = std::exchange(yielding, generator.yielded);
                const auto savedReturn = std::exchange(returnType, generator.returned.type);
                const auto savedPattern = std::exchange(returnPattern, generator.returned.pattern);
                auto savedControls = std::exchange(controls, {});
                const auto entry = std::exchange(reachable, true);
                const auto at = ast(file).stmts[fn.body->index].source;
                const auto outerReturn = std::exchange(mayReturn, false);
                const auto before = result.diagnostics.size();
                const bool fallsThrough = statement(file, *fn.body, returnType);
                const auto& resultType = result.table[returnType];
                if (fallsThrough && returnType.index > inferred.index && resultType.name != "void" && !index.files.at(file)->hasError(at))
                    fail(closing(at), "type.return-path", "The end of this function is reachable without a return value.");
                if constexpr (std::is_same_v<Callable, FunctionDecl>) {
                    if (!yielding && !fallsThrough && !mayReturn && fn.name && !current && !validatingDefault()
                        && returnType.index > inferred.index && resultType.name != "^"
                        && !entryPoint
                        && !index.files.at(file)->hasError(at)
                        && std::none_of(result.diagnostics.begin() + before, result.diagnostics.end(),
                            [](const Diagnostic& d) { return d.severity == DiagnosticSeverity::Error; }))
                        result.diagnostics.push_back(neverReturnsWarning(ast(file).types[fn.result.index].source));
                }
                mayReturn = outerReturn;
                reachable = entry;
                controls = std::move(savedControls);
                returnType = savedReturn;
                returnPattern = savedPattern;
                yielding = savedYield;
            }
        }

        inline Visibility typeVisibility(ID type) const {
            const auto& shape = result.table[type];
            if ((shape.form == TypeForm::Nominal || shape.form == TypeForm::Trait) && shape.declaration) {
                const auto declaration = declarationOf(type);
                if (!index.cImports.translatedFiles.contains(declaration.file))
                    return index.graph.visibilityOf(declaration);
            }
            return Visibility::Exported;
        }

        inline ID leastVisibleType(ID type, std::map<ID, ID>& visited) {
            const auto [memo, fresh] = visited.emplace(type, type);
            if (!fresh || typeVisibility(type) == Visibility::Private) return memo->second;
            const auto& shape = result.table[type];
            if (shape.form == TypeForm::AliasDeclaration) {
                const auto ref = declarationOf(type);
                const auto& alias = std::get<AliasDecl>(syntaxOf(ref));
                auto& definition = typeAlias(ref, *alias.parameters);
                if (definition.parameters) {
                    const auto at = ast(ref.file).types[alias.target.index].source;
                    return memo->second = leastVisibleType(aliasTarget(ref, alias, definition, definition.parameters->parameters, at), visited);
                }
            }
            auto least = type;
            auto check = [&](ID part) {
                const auto candidate = leastVisibleType(part, visited);
                if (typeVisibility(candidate) < typeVisibility(least)) least = candidate;
            };
            for (auto part : shape.parts) check(part);
            for (auto capture : shape.captures) check(capture);
            return memo->second = least;
        }

        static inline std::string_view visibilityName(Visibility visibility) {
            switch (visibility) {
                case Visibility::Private: return "private";
                case Visibility::Public: return "public";
                case Visibility::Exported: return "exported";
            }
            return {};
        }

        std::set<SourceRange> reportedInterfaces;

        inline SourceRange typeDeclarationSite(DeclarationRef ref) const {
            const auto& node = ast(ref.file).decls[ref.declaration.index];
            return std::visit([&](const auto& decl) -> SourceRange {
                if constexpr (requires { decl.name; }) {
                    if (decl.name) return decl.name->at.source;
                }
                return node.source;
            }, node.syntax);
        }

        inline void interfaceType(Visibility visibility, ID type, SourceRange at, std::string_view owner = "This declaration") {
            std::map<ID, ID> visited;
            const auto least = leastVisibleType(type, visited);
            const auto level = typeVisibility(least);
            if (level >= visibility) return;
            const auto declaration = declarationOf(least);
            const auto& uses = names.at(at.file).uses;
            if (const auto use = std::ranges::find_if(uses, [&](const NameUse& use) {
                const auto* ref = identityOf(use.target);
                return at.begin <= use.range.begin && use.range.end <= at.end && ref && *ref == declaration;
            }); use != uses.end()) at = use->range;
            if (!reportedInterfaces.insert(at).second) return;
            const auto name = result.table[least].name;
            fail(at, "type.interface-visibility", std::string(owner) + " is " + std::string(visibilityName(visibility))
                + ", but " + diagnosticCode(name) + " is " + std::string(visibilityName(level)) + ".",
                "Increase the visibility of " + diagnosticCode(name) + " or lower the visibility of the declaration.",
                {{typeDeclarationSite(declaration), "Type or trait declared here"}});
        }

        inline void writtenInterfaceType(FileID file, Visibility visibility, std::optional<TypeID> written, bool pack = false) {
            if (!written) return;
            const auto previous = std::exchange(readingPackPattern, pack);
            const auto resolved = type(file, *written);
            readingPackPattern = previous;
            interfaceType(visibility, resolved, ast(file).types[written->index].source);
        }

        inline void interfaceParameters(FileID file, Visibility visibility, const std::optional<ComptimeParameterList>& parameters) {
            if (!parameters) return;
            for (const auto& parameter : parameters->items) {
                writtenInterfaceType(file, visibility, parameter.constraint);
                if (!parameter.category) continue;
                const auto category = interner.text(*parameter.category);
                if (category != "type" && category != "enum" && category != "trait") continue;
                for (const auto& operand : parameter.defaults) {
                    const auto at = std::visit([&](auto id) {
                        if constexpr (std::is_same_v<decltype(id), TypeID>) return ast(file).types[id.index].source;
                        else return ast(file).exprs[id.index].source;
                    }, operand);
                    interfaceType(visibility, category == "trait" ? traitOperand(file, operand) : typeArgument(file, operand), at);
                }
            }
        }

        inline void memberInterfaces(FileID file, Visibility visibility, const std::vector<DeclID>& members, bool defaultPublic) {
            bool section = defaultPublic;
            for (auto id : members) {
                bool shared = section;
                if (const auto* wrapper = std::get_if<MemberDecl>(&ast(file).decls[id.index].syntax)) {
                    if (wrapper->visibility) shared = interner.text(*wrapper->visibility) == "public";
                    id = wrapper->declaration;
                }
                const auto& syntax = ast(file).decls[id.index].syntax;
                if (const auto* specifier = std::get_if<VisibilityDecl>(&syntax)) {
                    section = specifier->visibility && interner.text(*specifier->visibility) == "public";
                }
                else if (shared || std::holds_alternative<OperatorDecl>(syntax)) checkInterface({file, id}, visibility);
            }
        }

        inline void checkInterface(DeclarationRef ref, Visibility visibility) {
            if (visibility == Visibility::Private || index.cImports.translatedFiles.contains(ref.file)) return;
            const auto file = ref.file;
            const auto& syntax = syntaxOf(ref);
            if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                interfaceParameters(file, visibility, fn->comptimeParameters);
                writtenInterfaceType(file, visibility, fn->result);
                for (const auto& param : fn->parameters.items) writtenInterfaceType(file, visibility, param.type, param.pack);
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&syntax)) {
                if (op->comptimeParameters) parameterPattern({file, ref.declaration.index}, *op->comptimeParameters);
                interfaceParameters(file, visibility, op->comptimeParameters);
                writtenInterfaceType(file, visibility, op->result ? op->result : op->operation.conversion);
                for (const auto& param : op->parameters.items) writtenInterfaceType(file, visibility, param.type, param.pack);
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                    const auto& item = vars->declarators[i];
                    if (item.comptimeParameters) parameterPattern({file, ref.declaration.index}, *item.comptimeParameters);
                    interfaceParameters(file, visibility, item.comptimeParameters);
                    const auto written = type(file, vars->type);
                    if (result.table.valueType(written) == inferred && item.name) {
                        if (!item.comptimeParameters) interfaceType(visibility, declarationType({file, ref.declaration, i}), item.name->at.source);
                        else checkInferredConstantInterface({file, ref.declaration, i}, item, visibility);
                    }
                    else writtenInterfaceType(file, visibility, vars->type);
                }
            }
            else if (const auto* field = std::get_if<FieldDecl>(&syntax)) {
                writtenInterfaceType(file, visibility, field->type);
            }
            else if (const auto* field = std::get_if<FieldRequirementDecl>(&syntax)) {
                writtenInterfaceType(file, visibility, field->type);
            }
            else if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                interfaceParameters(file, visibility, alias->parameters);
                if (alias->parameters && !alias->trait) {
                    auto& definition = typeAlias(ref, *alias->parameters);
                    if (definition.parameters) {
                        const auto at = ast(file).types[alias->target.index].source;
                        interfaceType(visibility, aliasTarget(ref, *alias, definition, definition.parameters->parameters, at), at);
                    }
                }
                else if (alias->parameters) writtenInterfaceType(file, visibility, alias->target);
                else interfaceType(visibility, declarationType(ref), ast(file).types[alias->target.index].source);
            }
            else if (const auto* record = std::get_if<TypeDecl>(&syntax)) {
                interfaceParameters(file, visibility, record->parameters);
                memberInterfaces(file, visibility, record->body.members, false);
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                interfaceParameters(file, visibility, enumeration->parameters);
                writtenInterfaceType(file, visibility, enumeration->trait);
                writtenInterfaceType(file, visibility, enumeration->tagType);
                for (const auto& item : enumeration->body.variants)
                    if (const auto* variant = std::get_if<Variant>(&item)) writtenInterfaceType(file, visibility, variant->payload);
                memberInterfaces(file, visibility, enumeration->body.members, true);
            }
            else if (const auto* trait = std::get_if<TraitDecl>(&syntax)) {
                interfaceParameters(file, visibility, trait->parameters);
                memberInterfaces(file, visibility, trait->body.members, true);
            }
        }

        inline void checkInferredConstantInterface(DeclarationRef ref, const Declarator& item, Visibility visibility) {
            const auto at = item.name->at.source;
            // Infer the definition's type with symbolic comptime parameters. The
            // caller's actual arguments never participate in this interface check.
            auto diagnostic = checkingTrial([&](TypeChecker& trial) -> std::optional<Diagnostic> {
                trial.constantSlot = ref.declarator;
                const auto inferredType = trial.constantExpression(ref.file, item.initializer, fixedType(inferred));
                const auto before = trial.result.diagnostics.size();
                trial.interfaceType(visibility, inferredType, at);
                if (trial.result.diagnostics.size() == before) return {};
                return trial.result.diagnostics.back();
            });
            if (diagnostic && reportedInterfaces.insert(at).second) fail(std::move(*diagnostic));
        }

        inline void checkGenericImplementationInterface(DeclarationRef ref, ID owner) {
            if (typeVisibility(owner) == Visibility::Private) return;
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            if (impl.trait.empty() || !impl.trait.back().name) return;
            const auto& segment = impl.trait.back();
            const auto& uses = names.at(ref.file).uses;
            const auto use = std::ranges::find(uses, segment.name->at.source, &NameUse::range);
            if (use == uses.end()) return;
            const auto* trait = identityOf(use->target);
            if (!trait) return;
            const auto& syntax = syntaxOf(*trait);
            if (!std::holds_alternative<TraitDecl>(syntax) && !std::holds_alternative<AliasDecl>(syntax)) return;
            const auto identity = segment.arguments ? traitApplication(ref.file, *trait, *segment.arguments) : declarationType(*trait);
            checkImplementationInterface(segment, owner, identity);
        }

        inline void checkInterfaces() {
            for (const auto& [site, visibility] : index.graph.visibility)
                checkInterface({site.first, DeclID{site.second}}, visibility);
            for (const auto& [site, members] : index.members) {
                if (!typeParameters.contains(site)) continue;
                const DeclarationRef type{site.first, DeclID{site.second}};
                const auto& syntax = syntaxOf(type);
                const auto* record = std::get_if<TypeDecl>(&syntax);
                const auto& name = record ? record->name : std::get<EnumDecl>(syntax).name;
                if (!name) continue;
                const auto owner = nominal(type, *name);
                for (auto impl : members.implementations) checkGenericImplementationInterface(impl, owner);
                if (auto found = genericImplementations.find(site); found != genericImplementations.end())
                    for (auto impl : found->second) checkGenericImplementationInterface(impl, owner);
            }
            for (const auto& [site, refs] : aliasedImplementations)
                for (const auto& impl : refs) checkGenericImplementationInterface(impl.implementation, impl.pattern.signature);
        }

        inline void checkImplementationInterface(const PathSegment& segment, ID owner, ID identity) {
            const auto visibility = std::min(typeVisibility(owner), typeVisibility(identity));
            if (visibility == Visibility::Private) return;
            const auto& parts = result.table[identity].parts;
            for (std::size_t i = 0; i < parts.size(); ++i) {
                auto at = segment.name->at.source;
                if (segment.arguments) {
                    const auto& arguments = segment.arguments->items;
                    at = i < arguments.size()
                        ? std::visit([](const auto& item) { return item.at.source; }, arguments[i])
                        : segment.arguments->at.source;
                }
                interfaceType(visibility, parts[i], at, "This trait implementation's interface");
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
            else if (const auto* visibility = std::get_if<TopLevelVisibilityDecl>(&syntax)) declaration(file, visibility->declaration, body);
            else if (const auto* member = std::get_if<MemberDecl>(&syntax)) declaration(file, member->declaration, body);
            else if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                if (alias->parameters && !alias->trait) {
                    auto& definition = typeAlias(ref, *alias->parameters);
                    if (definition.parameters)
                        aliasTarget(ref, *alias, definition, definition.parameters->parameters, ast(file).decls[id.index].source);
                }
                else {
                    const auto actual = declarationType(ref);
                    bind(alias->name, {actual, writtenPattern(file, alias->target, actual)});
                }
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
                    fail(at, "type.operator-receiver", "An operator function needs a `self` receiver.");
                const auto sig = declarationType(ref);
                const auto returns = op->result ? type(file, *op->result) : deferred;
                if ((name == "++" || name == "--") && returns != result.table.primitive("void"))
                    fail(at, "type.operator-result", "Increment and decrement must return `void`.");
                if ((name == "==" || name == "<" || name == ">") && returns != result.table.primitive("bool"))
                    fail(at, "type.operator-result", "A comparison operator must return `bool`.");
                if (
                    name == "if"
                    && op->result
                    && !std::holds_alternative<BuiltinType>(ast(file).types[op->result->index].syntax)
                    && returns != deferred
                    && returns != error
                    && returns != result.table.primitive("bool")
                )
                    fail(at, "type.condition-result", "`op if` must return `bool`.");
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
                const bool entryPoint = fn->name && interner.text(fn->name->symbol) == "main" && !ast(file).module && !owners.contains({file, id.index});
                if (body && entryPoint) {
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
                        fail(at, "type.entry-result", "The entry point must return `i32`.");
                }
                if (body && type(file, fn->result) == inferred) fail(ast(file).types[fn->result.index].source, "type.return-type", "Write the return type of a named function.");
                if (body && fn->body && (fn->comptimeParameters || runtimePacks(fn->parameters))) {
                    const auto returns = type(file, fn->result);
                    if (result.table[returns].form == TypeForm::Iterator && hasSourceYield(ast(file), *fn->body))
                        generatorParameters(fn->parameters);
                }
                if (index.cImports.external(ref) || !body || fn->comptimeParameters || runtimePacks(fn->parameters) || (callable == deferred && type(file, fn->result) == deferred)) return;
                if (!permits(ref, fn->condition, fn->name, {}, {}, {}, fn->condition ? fn->condition->at.source : ast(file).decls[id.index].source)) {
                    if (fn->body) markBranch(ast(file).stmts[fn->body->index].source, false);
                    return;
                }
                functionBody(file, *fn, callable, entryPoint);
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                    const auto& item = vars->declarators[i];
                    if (item.comptimeParameters) {
                        if (body) {
                            if (writtenMutableType(file, vars->type))
                                fail(item.at.source, "type.constant-mutable", "A parametric constant must be immutable.");
                            const auto& expr = ast(file).exprs[item.initializer.index];
                            if (
                                const auto* binary = std::get_if<BinaryExpr>(&expr.syntax);
                                binary
                                && (interner.text(binary->operation) == "|" || interner.text(binary->operation) == "&")
                                && (namesType(file, binary->left) || namesType(file, binary->right))
                            )
                                fail(expr.source, "type.trait-operand", "The trait expression needs grouping for the `in` query.", "Enclose the trait expression in parentheses.");
                            if (runtimeInput(file, item.initializer))
                                invalidConstantInitializer(ast(file).exprs[item.initializer.index].source);
                        }
                        continue;
                    }
                    auto declaredType = declarationType({file, id, i});
                    // declarationType already checked the initializer of an inferred binding.
                    const bool deduced = current && body && result.table.valueType(type(file, vars->type)) == inferred;
                    const auto pattern = deduced ? expressionPattern(file, item.initializer) : writtenPattern(file, vars->type, declaredType);
                    bind(item.name, bindingType({declaredType, pattern}, writtenMutableType(file, vars->type)));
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