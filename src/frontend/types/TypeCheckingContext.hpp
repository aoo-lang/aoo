#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "GenericBodyChecks.hpp"
#include "syntax/generators.hpp"
#include "GenericFunction.hpp"
#include "InstantiationLimits.hpp"
#include "IntegerValue.hpp"
#include "LiteralEvaluator.hpp"
#include "LiteralTyper.hpp"
#include "SignatureSyntax.hpp"
#include "resolve/NameIndex.hpp"
#include "semanticTypes.hpp"

namespace AOO::Frontend {
    struct TypeCheckingContext {
        const NameIndex& index;
        const std::map<FileID, FileNames>& names;
        const Interner& interner;
        const std::size_t maxInstantiationDepth;

    protected:
        inline TypeCheckingContext(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner, std::size_t depth) :
            index(index),
            names(names),
            interner(interner),
            maxInstantiationDepth(depth)
        {}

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

        enum struct ExpressionUse;
        std::optional<SourceRange> operatorOperandRange;
        using OperatorOperandKey = std::tuple<FileID, std::size_t, std::size_t, ExpansionPath, ExpressionUse, bool, bool, bool, bool>;
        std::map<OperatorOperandKey, ID> checkedOperandOperators;
        std::vector<std::optional<SourceRange>> operandExits;

        struct OperatorOperandScope {
            TypeCheckingContext& checker;
            std::optional<SourceRange> previous;
            std::map<OperatorOperandKey, ID> saved;
            std::size_t firstExit;
            bool owns = false;
            OperatorOperandScope(TypeCheckingContext& checker, SourceRange range) : checker(checker), firstExit(checker.operandExits.size()) {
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

        // Only a parameter declared with the meta-trait names a constraint.
        // Both 'type' and 'enum' instead supply a type for later values.
        std::set<ID> traitKindParameters;

        inline const std::map<Site, ID>& lexicalBindings(const NameUse& use) {
            const auto at = *use.target.binding;
            if (current && current->contains(use.range) && local.bindings.contains({at.file, at.begin})) return local.bindings;
            const auto& bindings = scope(at).bindings;
            if ((use.target.kind == "comptime-parameter" || use.target.kind == "pack") && !bindings.contains({at.file, at.begin})) return global.bindings;
            return bindings;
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
                TypeCheckingContext& checker;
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

        inline bool namesTypePack(const NameUse& name) const {
            if (name.target.kind != "pack" || !name.target.binding) return false;
            const Site site{name.target.binding->file, name.target.binding->begin};
            if (runtimePackBindings.contains(site)) return false;
            const auto pattern = global.bindings.find(site);
            return pattern != global.bindings.end() && result.table[pattern->second].form == TypeForm::Parameter;
        }

        bool needConstant = false;
        bool shortCircuited = false;

        inline bool typeValueParameter(ID parameter) const {
            if (!result.table[parameter].declaration) return false;
            const auto& owner = syntaxOf(declarationOf(parameter));
            return std::holds_alternative<AliasDecl>(owner) || std::holds_alternative<TypeDecl>(owner)
                || std::holds_alternative<EnumDecl>(owner) || std::holds_alternative<TraitDecl>(owner);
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

        std::set<SourceRange> invalidCallableTypes;

        inline ID rejectCallableType(CallableTypeHole hole) {
            if (index.files.at(hole.source.file)->hasError(hole.source)) return error;
            if (invalidCallableTypes.insert(hole.source).second)
                fail(hole.source, hole.returns ? "type.return-type" : "type.parameter-type",
                    hole.returns ? "Write the return type of the callable." : "Write the runtime parameter type.");
            return error;
        }

        inline ID requireWrittenCallableType(FileID file, TypeOrExpr syntax, ID type, bool returns) {
            if (type == error || concreteType(type)) return type;
            std::set<ID> visited;
            const auto hasInferredType = [&](auto&& self, ID part) -> bool {
                return part == inferred || (visited.insert(part).second
                    && std::ranges::any_of(result.table[part].parts, [&](ID child) { return self(self, child); }));
            };
            if (!hasInferredType(hasInferredType, type)) return type;
            return rejectCallableType(callableTypeHole(ast(file), syntax, interner, returns)
                .value_or(CallableTypeHole{operandRange(file, syntax), returns}));
        }

        enum struct SignatureSource { Declaration, WrittenType, Lambda };

        inline ID callableType(SemanticType shape) {
            for (auto part : shape.parts)
                if (part == deferred || part == inferred || part == error) return part == error ? error : deferred;
            return result.table.intern(std::move(shape));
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

        inline ID elementPattern(ID pattern) const {
            const auto& parts = result.table[result.table.valueType(pattern)].parts;
            return parts.empty() ? deferred : result.table.valueType(parts.front());
        }

        using ConditionKey = std::tuple<FileID, std::size_t, std::optional<ID>, std::vector<ID>>;
        std::map<ConditionKey, std::optional<bool>> evaluatedConditions;
        std::set<std::tuple<FileID, std::size_t, FileID, std::size_t>> conditionErrors;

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

        inline bool genericDeclaration(ID id) const {
            const auto& shape = result.table[id];
            if (shape.form == TypeForm::AliasDeclaration) return true;
            if (shape.form != TypeForm::Nominal || !shape.parts.empty() || !shape.declaration) return false;
            const auto& syntax = syntaxOf(declarationOf(id));
            if (const auto* record = std::get_if<TypeDecl>(&syntax)) return record->parameters.has_value();
            const auto* enumeration = std::get_if<EnumDecl>(&syntax);
            return enumeration && enumeration->parameters.has_value();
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
                || shape.dependentExpression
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

        std::map<std::pair<DependentExpression, ID>, std::optional<ID>> evaluatedExpressions;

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
                && (to.length == from.length || to.lengthParameter || to.dependentExpression || from.lengthParameter || from.dependentExpression)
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

        inline ID fieldPathError(SourceRange at, const PathSegment& segment) {
            if (segment.arguments)
                return fail(segment.arguments->at.source, "type.argument-count", "A field takes no compile-time arguments.");
            return fail(at, "type.field-path", "A field requires a receiver.", "Use member access with `.` or `->`.");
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

        inline const NameIndex::TypeMembers* membersOf(ID id) const {
            const auto& shape = result.table[id];
            if (!shape.declaration || shape.form != TypeForm::Nominal) return nullptr;
            const auto it = index.members.find(*shape.declaration);
            return it == index.members.end() ? nullptr : &it->second;
        }

        inline bool needsTypeInformation(ID id) const {
            const auto* members = membersOf(id);
            return !concreteType(id) || (members && !members->completeBody);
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

        inline ID traitAlias(ID target) {
            const auto form = result.table[target].form;
            if (form == TypeForm::Trait || form == TypeForm::TraitCombination || target.index <= inferred.index) return target;
            // An alias of one type still denotes a constraint, not a comptime value parameter.
            return result.table.wrap(TypeForm::TraitCombination, target);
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

        inline ID combination(std::string_view op, ID left, ID right) {
            if (left == error || right == error) return error;
            if (left == deferred || right == deferred) return deferred;
            return result.table.intern({TypeForm::TraitCombination, std::string(op), {left, right}});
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

        inline bool validatingDefault() const {
            return current && current->defaultMethod && result.table[*current->owner].form == TypeForm::TraitSelf;
        }

        inline const std::optional<ComptimeParameterList>& methodParameters(DeclarationRef ref) const {
            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(ref))) return fn->comptimeParameters;
            return operatorDecl(ref).comptimeParameters;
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

        inline const OperatorDecl& operatorDecl(DeclarationRef ref) const {
            return std::get<OperatorDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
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

        struct DispatchLayout {
            std::vector<DeclarationRef> slots;
            std::size_t fields = 0;
        };

        std::map<Site, DispatchLayout> dispatchLayouts;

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

        inline bool knownTypePattern(ID id) const {
            if (id.index <= inferred.index) return false;
            const auto& type = result.table[id];
            return std::ranges::all_of(type.parts, [&](ID part) { return knownTypePattern(part); })
                && std::ranges::all_of(type.captures, [&](ID capture) { return knownTypePattern(capture); });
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

        inline bool memberValueError(FileID file, ExprID id, const MemberExpr& member, ExpressionUse context) {
            const auto& checked = record(file, id);
            if (context != ExpressionUse::Callee && !checked.receiver.empty()) {
                fail(ast(file).exprs[id.index].source, "type.bound-method-value",
                    "A method reached through a value must be called.", "Use the type path or write a lambda.");
                return true;
            }
            if (!member.member.arguments || !checked.target) return false;
            const auto& declaration = syntaxOf(*checked.target);
            if (const auto* fn = std::get_if<FunctionDecl>(&declaration); fn && fn->comptimeParameters) return false;
            fail(member.member.arguments->at.source, "type.argument-count", std::holds_alternative<FieldDecl>(declaration)
                ? "A field takes no compile-time arguments." : "This member takes no compile-time arguments.");
            return true;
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

        inline bool dependsOnParameter(SourceRange at) const {
            const auto& uses = parameterUses.at(at.file);
            const auto it = std::ranges::lower_bound(uses, at.begin, {}, [](const NameUse* use) { return use->range.begin; });
            return it != uses.end() && (*it)->range.begin < at.end;
        }

        std::map<std::tuple<ID, FileID, std::size_t>, ID> fieldDefaultValues;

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

        inline SourceRange initializerSite(SourceRange at, const InitializerExpr& init) const {
            if (current && currentID < result.instances.size() && current == &result.instances[currentID]
                && std::ranges::any_of(init.items, &InitializerItem::expansion)) {
                const auto call = instanceUses.find(currentID);
                if (call != instanceUses.end()) return call->second;
            }
            return closing(at);
        }

        static inline bool comparableCallable(const SemanticType& shape) {
            return shape.form == TypeForm::Function || (shape.form == TypeForm::Closure && shape.captures.empty());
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

        inline ID iterationElement(ID iter, bool view) const {
            if (result.table[iter].form != TypeForm::Iterator) return error;
            const auto yielded = result.table[iter].parts.front();
            if (!view) return yielded;
            const auto& pointer = result.table[yielded];
            return pointer.form == TypeForm::Pointer ? pointer.parts.front() : error;
        }

        inline ID functionValue(FileID file, ExprID id, ID type, ExpressionUse context) {
            auto& checked = record(file, id);
            if (!checked.target || result.table[type].form != TypeForm::Closure || !checked.receiver.empty()) return type;
            const auto target = *checked.target;
            const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(target));
            if (!fn && !std::holds_alternative<OperatorDecl>(syntaxOf(target))) return type;
            if (fn && fn->contracts && context != ExpressionUse::Callee && std::ranges::any_of(fn->contracts->items,
                [&](const PartialVoid& contract) { return !contract.namesTransferredParameter(fn->parameters); }))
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

        inline const Variant& variantItem(DeclarationRef ref) const {
            return std::get<Variant>(std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax).body.variants[ref.declarator]);
        }

        inline ExprID ungroup(FileID file, ExprID id) const {
            while (const auto* group = std::get_if<GroupExpr>(&ast(file).exprs[id.index].syntax)) id = group->expression;
            return id;
        }

        // Overload resolution and MIR use the ungrouped designator. Keep its
        // call facts on the written parentheses too when resolution bypasses
        // ordinary GroupExpr checking.
        inline void recordGroupedCallee(FileID file, ExprID written, ExprID callee) {
            if (written == callee) return;
            const auto& checked = record(file, callee);
            while (written != callee) {
                record(file, written) = checked;
                written = std::get<GroupExpr>(ast(file).exprs[written.index].syntax).expression;
            }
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

        struct PendingComptimeArgument {
            const ComptimeArgument* argument = nullptr;
            ExpansionFrame frame;
        };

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

        inline ID expectedClosureType(ID expected) const {
            auto want = result.table.valueType(expected);
            if (result.table[want].form == TypeForm::Nullable) want = result.table[want].parts.front();
            return result.table[want].form == TypeForm::Closure ? want : deferred;
        }

        inline const ComptimeParameterList& comptimeParameters(const FunctionDecl& fn) const {
            static const ComptimeParameterList empty{};
            return fn.comptimeParameters ? *fn.comptimeParameters : empty;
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

        inline bool floatingType(ID type) const {
            const auto& shape = result.table[type];
            return shape.form == TypeForm::Primitive && (shape.name == "f32" || shape.name == "f64");
        }

        inline ID floatBitsType(ID type) {
            return result.table.primitive(result.table[type].name == "f32" ? "u32" : "u64");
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

        inline ID canonicalDefinitionType(ID id, std::map<ID, ID>& checked) {
            if (id.index <= inferred.index) return id;
            if (const auto known = checked.find(id); known != checked.end()) return known->second;
            auto shape = result.table[id];
            // A direct length parameter retains its binding identity even if
            // substitution must later reevaluate the source of its use.
            if (shape.lengthParameter) shape.dependentExpression.reset();
            if (shape.form == TypeForm::PackElement) shape.packIndexSource.reset();
            for (auto& part : shape.parts) part = canonicalDefinitionType(part, checked);
            for (auto& capture : shape.captures) capture = canonicalDefinitionType(capture, checked);
            const auto canonical = result.table.intern(std::move(shape));
            checked.emplace(id, canonical);
            return canonical;
        }

        inline void prepareDefinitionEvaluation(FileID file) {
            if (result.files.contains(file)) return;
            result.files[file].expressions.resize(ast(file).exprs.size());
            literalSubtrees[file].resize(ast(file).exprs.size());
        }

        inline void warnDiscarded(FileID file, BodySyntax body, bool condition) {
            // GenericBodyChecks owns definition-level warnings for generic code.
            if (!reachable || validatingDefault() || (current && current->contains(bodyRange(file, body)))) return;
            if (auto warning = unreachableBranch(ast(file), body, condition);
                warning && unreachableWarnings.emplace(file, warning->range.begin).second)
                discardedWarnings.push_back(std::move(*warning));
        }

        inline TypedStatement& statementRecord(FileID file, StmtID id) {
            const auto at = ast(file).stmts[id.index].source;
            if (auto* expansion = activeExpansion(at)) return expansion->statements[id.index];
            return current && current->contains(at) ? current->statements[id.index] : result.files.at(file).statements[id.index];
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

        inline bool usesTypeAlias(SourceRange at) const {
            const auto uses = aliasUses.find(at.file);
            if (uses == aliasUses.end()) return false;
            const auto first = std::ranges::lower_bound(uses->second, at.begin);
            return first != uses->second.end() && *first < at.end;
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
    };
} // namespace AOO::Frontend