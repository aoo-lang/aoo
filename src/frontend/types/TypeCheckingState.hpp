#pragma once

#include <algorithm>
#include <cstddef>
#include <deque>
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
#include "InstantiationLimits.hpp"
#include "SignatureSyntax.hpp"
#include "resolve/NameIndex.hpp"
#include "semanticTypes.hpp"

namespace AOO::Frontend {
    struct CursorBody {
        struct Path {
            TypeOrExpr base;
            SourceRange name;
        };
        std::optional<DeclarationRef> declaration;
        std::optional<std::pair<FileID, ExprID>> member;
        std::optional<Path> path;
        std::optional<SourceRange> extent;
        std::optional<SourceRange> placeholder;
    };

    struct TypeCheckingState {
        const NameIndex& index;
        const std::map<FileID, FileNames>& names;
        const Interner& interner;
        const std::size_t maxInstantiationDepth;

    protected:
        inline TypeCheckingState(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner, std::size_t depth) :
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
        const CursorBody* cursorBody = nullptr;
        bool checkingCursorMethodCondition = false;
        inline bool checksBody(DeclarationRef ref) const { return !cursorBody || cursorBody->declaration == ref; }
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
            bool pointerForwarded = false;
            bool forwardsReadOnlyPointer = false;
            bool invalidForwardingForm = false;
            std::optional<ID> writtenTrait{};
        };
        struct PendingRequirement {
            const ComptimeParameterList* parameters;
            std::vector<ID> arguments;
            SourceRange at;
            ID trait;
        };
        std::map<ID, std::vector<std::pair<ID, DeclarationRef>>> pointerForwarding;
        std::set<SourceRange> invalidForwardingForms;
        std::set<std::tuple<ID, ID, SourceRange, SourceRange>> pointerForwardingOverlaps;
        std::set<Site> forwardingTraitDeclarations;
        bool collectingImplementations = true;
        std::vector<PendingRequirement> pendingRequirements;
        std::vector<std::pair<ID, SourceRange>> pendingTypes;
        std::set<ID> rejectedTypes;
        std::map<ID, std::vector<ImplementedTrait>> implementations;
        std::map<Site, NameIndex::TypeMembers> traits;
        std::map<Site, GenericFunction> traitParameters;
        std::set<Site> activeTraitAliases;
        std::set<SourceRange> dependentShortNames;
        std::map<std::size_t, SourceRange> instanceUses;
        struct InstantiationEdge {
            std::optional<std::size_t> caller;
            std::size_t callee;
            SourceRange site;
        };
        std::vector<InstantiationEdge> instantiationEdges;
        std::map<Site, ID> implementationOwners;
        std::map<Site, ID> constructedReceiverPatterns;
        std::set<Site> rejectedImplementationDefinitions;
        std::map<Site, std::vector<DeclarationRef>> genericImplementations;
        struct AliasedImplementation {
            DeclarationRef implementation;
            GenericFunction pattern;
            const ComptimeParameterList* parameters;
        };
        std::map<Site, std::vector<AliasedImplementation>> aliasedImplementations;
        struct ConstructedImplementation {
            DeclarationRef implementation;
            GenericFunction pattern;
            ComptimeParameterList parameters;
        };
        std::map<TypeForm, std::vector<ConstructedImplementation>> constructedImplementations;
        std::map<std::pair<ID, ID>, std::size_t> activeTraitQueries;
        std::set<std::pair<ID, ID>> cyclicTraitQueries;
        std::set<std::pair<std::pair<ID, ID>, SourceRange>> traitQueryErrors;
        std::size_t traitCycleFailures = 0;
        std::size_t traitQueryFailures = 0;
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
            bool writableBinding = false;
            ID stringLiteral = deferred;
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
            Expected binding{bindingType(value.type, mut), bindingType(value.pattern, mut)};
            binding.writableBinding = mut;
            return binding;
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
            TypeCheckingState& checker;
            std::optional<SourceRange> previous;
            std::map<OperatorOperandKey, ID> saved;
            std::size_t firstExit;
            bool owns = false;
            OperatorOperandScope(TypeCheckingState& checker, SourceRange range) : checker(checker), firstExit(checker.operandExits.size()) {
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
        std::map<std::tuple<FunctionInstance*, Site, ExpansionPath>, ID> constantsByBinding;
        std::map<Site, std::vector<SourceRange>> exposures;

        struct Guard {
            SourceRange arm, statement;
            const ConditionHead* head;
            bool yes;
        };
        std::map<FileID, std::vector<Guard>> guards;
        std::map<FileID, std::vector<std::pair<SourceRange, StmtID>>> loopRanges;
        std::map<FileID, std::vector<std::vector<SourceRange>>> matchArmRanges;
        std::set<Site> definitionPendingMatches;
        std::map<FileID, std::vector<std::pair<SourceRange, StmtID>>> blockStatements;
        std::map<FileID, std::vector<StmtID>> jumpStatements;
        std::set<std::pair<Site, std::optional<SourceRange>>> queryingExposure;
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
        std::map<FileID, std::vector<const NameUse*>> typedUses;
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
            std::map<std::tuple<FileID, std::size_t, ExpansionPath>, ID> expandedSyntaxTypes;
            std::map<Key, ID> declared;
            std::set<Key> active;
            std::set<Key> initialized;
            std::map<Site, ID> bindingPatterns;
            std::map<Site, TypeOrExpr> storageBindingSources;
            std::map<std::tuple<FileID, std::size_t, ExpansionPath>, ID> expressionPatterns, applicationPatterns;
            std::set<std::tuple<FileID, std::size_t, ExpansionPath>> variantOnlyExpressions;
            std::set<Site> variantOnlyBindings;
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

        // Field packs can expand in a non-generic function, without a FunctionInstance.
        std::map<Site, std::size_t> fileExpansionEnds;

        inline TypedExpansion* activeExpansion(SourceRange at) {
            if (current != expansionOwner || expansionPath.empty()) return nullptr;
            if (current) return current->contains(at) ? &current->expansions[expansionPath] : nullptr;
            const auto start = expansionPath.back().first;
            const auto it = fileExpansionEnds.find({at.file, start});
            if (it == fileExpansionEnds.end() || at.begin < start || at.end > it->second) return nullptr;
            return &result.fileExpansions[{at.file, expansionPath}];
        }

        bool checkingDefinitions = false;
        bool recordingDefinitionBranches = false;
        bool recordingAliasApplications = false;
        bool recordEditorActions = false;
        bool recordMemoryLayouts = false;
        std::size_t currentID = 0;
        std::map<Site, GenericFunction> generics, typeParameters;
        std::set<Site> visitedParameterLists;
        std::map<ID, SourceRange> instantiationSites;
        // A missing argument can be reached through a type whose syntax only occurs in a member.
        std::map<ID, SourceRange> writtenTypeApplications;
        std::map<ID, std::set<ID>> typeApplicationParents;
        std::optional<ID> specializingType;
        std::optional<SourceRange> evaluatingTypeSyntax;
        struct MissingTypeApplication {
            Site declaration;
            std::set<ID> owners;
        };
        std::map<SourceRange, MissingTypeApplication> missingTypeApplications;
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
            std::optional<DeclarationRef> field;
        };
        struct TypeParent {
            ID owner;
            std::size_t depth;
        };
        std::map<ID, TypeParent> typeParents;
        std::set<Site> depthErrors;
        std::set<ID> evaluatingDup;
        std::map<ID, std::size_t> activeDuplications;
        struct DupConditionScope {
            ID owner;
            SourceRange source;
            std::size_t depth, traitDepth, conditionDepth;
        };
        std::optional<DupConditionScope> evaluatingDupCondition;
        std::size_t dupCycleFailures = 0;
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
            ID pattern = deferred;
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
            // Reuse the iteration-local scope for declarations in an unrolled
            // non-generic loop, including references from nested expansions.
            if (!current && !expansionOwner && !expansionPath.empty()) {
                const auto start = expansionPath.front().first;
                const auto it = fileExpansionEnds.find({at.file, start});
                if (it != fileExpansionEnds.end() && start <= at.begin && at.end <= it->second)
                    return {nullptr, 0, &local};
            }
            return {nullptr, 0, &global};
        }

        inline Scope& scope(SourceRange at) { return *environment(at).bindings; }

        inline void rememberStorageBinding(const std::optional<SpelledName>& name, TypeOrExpr source) {
            if (!current || !name) return;
            const auto at = name->at.source;
            scope(at).storageBindingSources.insert_or_assign(Site{at.file, at.begin}, source);
        }

        inline void rememberBindingConstant(SourceRange at, ID value) {
            auto* frame = environment(at).instance;
            constantsByBinding.insert_or_assign({frame, Site{at.file, at.begin}, frame == expansionOwner ? expansionPath : ExpansionPath{}}, value);
        }

        inline ID storedBindingConstant(SourceRange at) {
            auto* frame = environment(at).instance;
            auto path = frame == expansionOwner ? expansionPath : ExpansionPath{};
            const Site site{at.file, at.begin};
            for (;;) {
                const auto value = constantsByBinding.find({frame, site, path});
                if (value != constantsByBinding.end()) return value->second;
                if (path.empty()) return deferred;
                path.pop_back();
            }
        }

        inline TypedExpression& record(FileID file, ExprID id) {
            const auto at = ast(file).exprs[id.index].source;
            if (auto* expansion = activeExpansion(at)) return expansion->expressions[id.index];
            return result.expression(at, id, current);
        }

        inline const TypedExpression& readRecord(FileID file, ExprID id) {
            const auto at = ast(file).exprs[id.index].source;
            if (auto* expansion = activeExpansion(at)) return expansion->expressions[id.index];
            return result.readExpression(at, id, current);
        }

        inline void recordDefault(ASTOrigin at, ProgramTypes::DefaultSelection selection) {
            if (speculative) return;
            const auto caller = environment(at.source);
            const auto instance = caller.instance && caller.id < result.instances.size() && caller.instance == &result.instances[caller.id]
                ? std::optional{caller.id} : std::nullopt;
            auto& selections = result.defaultPlaceholders[at.source.file][at.origin];
            auto [item, added] = selections.try_emplace(instance, std::move(selection));
            if (added || !item->second || *item->second == selection) return;
            if (auto* previous = std::get_if<ProgramTypes::RuntimeDefault>(&*item->second)) {
                if (const auto* next = std::get_if<ProgramTypes::RuntimeDefault>(&selection); next && next->parameter == previous->parameter) {
                    previous->severalSelections = true;
                    return;
                }
            }
            if (auto* previous = std::get_if<ProgramTypes::ComptimeDefault>(&*item->second)) {
                if (const auto* next = std::get_if<ProgramTypes::ComptimeDefault>(&selection); next && previous->parameter == next->parameter) {
                    if (previous->differentValues || next->value.index <= inferred.index) return;
                    if (previous->value.index <= inferred.index) *previous = *next;
                    else {
                        previous->value = deferred;
                        previous->differentValues = true;
                    }
                    return;
                }
            }
            item->second.reset();
        }

        struct ComptimeDefaultSite {
            ASTOrigin at;
            const ComptimeParameter* parameter;
            std::size_t slot;
        };
        using ComptimeDefaultSites = std::vector<ComptimeDefaultSite>;

        inline void recordComptimeDefaults(const ComptimeDefaultSites& sites, const std::vector<ID>& values) {
            for (const auto& [at, parameter, slot] : sites)
                recordDefault(at, ProgramTypes::ComptimeDefault{parameter, values[slot]});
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
            const auto& checked = readRecord(file, id);
            if (checked.type.index <= inferred.index) return deferred;
            want = result.table.valueType(want);
            if (want.index <= inferred.index || result.table.inferredArray(want)) want = checked.type;
            if (checked.constantBits) return result.table.valueArgument(want, result.table.convertBits(*checked.constantBits, checked.type, want));
            return convertConstant(checked.constantValue.value_or(deferred), want);
        }

        inline bool ownsLiteralStorage(ID value) const {
            const auto& v = result.table[value];
            if (v.form != TypeForm::ValueArgument) return false;
            if (v.literalAddress || (!v.emptySlice && result.table[v.parts.front()].form == TypeForm::Slice)) return true;
            return std::ranges::any_of(v.elements.runs, [&](const auto& run) { return ownsLiteralStorage(run.second); });
        }

        std::set<Site> storedGlobalValues;
        std::set<SourceRange> literalComptimeDefaults;

        inline bool hasStoredResource(ID value) const {
            const auto& v = result.table[value];
            if (v.form != TypeForm::ValueArgument) return false;
            const auto& type = result.table[v.parts.front()];
            if (type.declaration) {
                const auto members = index.members.find(*type.declaration);
                if (members != index.members.end() && !members->second.destructors.empty()) return true;
            }
            return std::ranges::any_of(v.elements.runs, [&](const auto& run) { return hasStoredResource(run.second); });
        }

        inline bool needsRelocation(ID value, bool includeSliceStorage = true) const {
            const auto& v = result.table[value];
            if (v.form != TypeForm::ValueArgument) return false;
            if (v.address || v.literalAddress || (includeSliceStorage && !v.emptySlice && result.table[v.parts.front()].form == TypeForm::Slice)) return true;
            return std::ranges::any_of(v.elements.runs, [&](const auto& run) { return needsRelocation(run.second, includeSliceStorage); });
        }

        inline bool hasAddressConstant(ID value) const { return needsRelocation(value, false); }

        inline void setConstant(FileID file, ExprID id, ID value) {
            if (value == deferred) return;
            auto& checked = record(file, id);
            checked.constantValue = value;
            checked.constantBits = result.table[value].bits;
        }

        // Only a parameter declared with the meta-trait names a constraint.
        // Both 'type' and 'enum' instead supply a type for later values.
        std::set<ID> traitKindParameters;
        std::set<ID> unconstrainedTypeParameters;
        std::vector<std::map<Site, ID>> signatureBindings;

        inline const std::map<Site, ID>& lexicalBindings(const NameUse& use) {
            const auto at = *use.target.binding;
            if (current && current->contains(use.range) && local.bindings.contains({at.file, at.begin})) return local.bindings;
            for (auto frame = signatureBindings.rbegin(); frame != signatureBindings.rend(); ++frame)
                if (frame->contains({at.file, at.begin})) return *frame;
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
        std::optional<SourceRange> runtimePackPattern;
        std::optional<SourceRange> bareRuntimePack;
        std::optional<std::pair<SourceRange, std::size_t>> projectedRuntimeElement;
        std::vector<SourceRange> listPackPatterns;
        std::set<std::pair<SourceRange, std::vector<ID>>> failedListExpansions;
        std::map<std::tuple<SourceRange, ID, std::uint64_t>, SourceRange> failedPackIndices;

        inline bool runtimePacks(const Parameters& parameters) const {
            return std::ranges::any_of(parameters.items, &Parameter::pack);
        }

        struct ExpansionFrame {
            ExpansionPath path;
        };
        template<typename Action>
        inline decltype(auto) inExpansion(const ExpansionFrame& frame, Action action) {
            struct Restore {
                TypeCheckingState& checker;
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
            return typePackBinding(*name.target.binding);
        }

        inline bool typePackBinding(SourceRange binding) const {
            const Site site{binding.file, binding.begin};
            if (runtimePackBindings.contains(site)) return false;
            const auto pattern = global.bindings.find(site);
            return pattern != global.bindings.end() && result.table[pattern->second].form == TypeForm::Parameter;
        }

        bool needConstant = false;
        bool shortCircuited = false;
        bool evaluatesConsumingMatch = false;
        bool deferDependentDupQuery = false;

        inline bool typeValueParameter(ID parameter) const {
            if (!result.table[parameter].declaration) return false;
            const auto& owner = syntaxOf(declarationOf(parameter));
            return std::holds_alternative<AliasDecl>(owner) || std::holds_alternative<TypeDecl>(owner)
                || std::holds_alternative<EnumDecl>(owner) || std::holds_alternative<TraitDecl>(owner);
        }

        std::set<Site> evaluatingDefaults;
        std::set<std::tuple<ID, FileID, std::size_t>> evaluatingFieldDefaults;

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
            const auto site = instance.callSite;
            std::optional<SourceRange> operatorSite;
            for (auto i = firstDiagnostic; i < result.diagnostics.size(); ++i) {
                auto& diagnostic = result.diagnostics[i];
                if (!instance.contains(diagnostic.range)) continue;
                if (!diagnostic.instantiation) {
                    diagnostic.instantiation = instanceID;
                    if (diagnostic.context.empty()) diagnostic.context = context;
                }
                if (!operatorSite && diagnostic.code == "type.binary-operator") operatorSite = diagnostic.range;
            }
            if (!context.empty() && !instance.owner && site && operatorSite)
                fail({
                    .code = "type.instantiation",
                    .message = "An operator required by this instantiation is unavailable.",
                    .range = *site,
                    .related = {{*operatorSite, "Required operator"}},
                    .context = context
                });
        }

        inline const AST& ast(FileID file) const { return index.files.at(file)->ast; }

        inline void markDefinitionOperation(std::size_t first, SourceRange operation) {
            if (!checkingDefinitions) return;
            for (auto& diagnostic : result.diagnostics | std::views::drop(first)) {
                const auto at = diagnostic.range;
                if (!diagnostic.definitionOperation && at.file == operation.file
                    && operation.begin <= at.begin && at.end <= operation.end)
                    diagnostic.definitionOperation = operation;
            }
        }

        inline ID fail(Diagnostic diagnostic) {
            if (diagnostic.severity == DiagnosticSeverity::Error) explainFailure();
            const auto at = diagnostic.range;
            if (!index.files.at(at.file)->hasError(at)) {
                if (
                    (diagnostic.originalRange || !activeTypeAliases.empty() || (current && current->trait))
                    && std::ranges::any_of(
                        result.diagnostics,
                        [&](const Diagnostic& d) {
                            return d.range.file == at.file && d.range.begin == at.begin && d.range.end == at.end
                                && d.code == diagnostic.code && d.message == diagnostic.message
                                && (!diagnostic.originalRange || d.originalRange == diagnostic.originalRange)
                                && (!current || !current->trait || !d.instantiation || *d.instantiation == currentID);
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
            const TypedBinding declaration{name->symbol, at, value.type,
                value.writableBinding || result.table[value.type].form == TypeForm::Mutable};
            if (auto* expansion = activeExpansion(at)) {
                state.bindings.insert_or_assign(site, value.type);
                if (value.pattern != value.type) state.bindingPatterns.insert_or_assign(site, value.pattern);
                else state.bindingPatterns.erase(site);
                auto& declarations = expansion->declarations;
                const auto existing = std::ranges::find(declarations, at, &TypedBinding::site);
                if (existing == declarations.end()) declarations.push_back(declaration);
                else *existing = declaration;
            } else if (state.bindings.emplace(site, value.type).second) {
                if (value.pattern != value.type) state.bindingPatterns.emplace(site, value.pattern);
                auto& declarations = current && current->contains(at) ? current->declarations : result.files.at(at.file).declarations;
                declarations.push_back(declaration);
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
            const auto before = result.table.size();
            const auto id = result.table.intern(std::move(shape));
            if (id.index == before && concreteType(id)) countInstance(at);
            return id;
        }

        inline std::optional<ID> typeApplicationParent(SourceRange at) const {
            if (evaluatingTypeSyntax && at.file == evaluatingTypeSyntax->file
                && evaluatingTypeSyntax->begin <= at.begin && at.end <= evaluatingTypeSyntax->end) return specializingType;
            return {};
        }

        inline void recordTypeApplicationParent(ID type, ID parent) {
            if (type != parent) typeApplicationParents[type].insert(parent);
        }

        inline void finishMissingTypeApplications() {
            if (missingTypeApplications.empty()) return;
            std::map<SourceRange, SourceRange> origins;
            for (const auto& [site, missing] : missingTypeApplications) {
                std::vector<ID> pending(missing.owners.begin(), missing.owners.end());
                std::set<ID> visited;
                std::optional<SourceRange> first;
                bool recursive = false;
                while (!pending.empty()) {
                    const auto type = pending.back();
                    pending.pop_back();
                    if (!visited.insert(type).second) continue;
                    recursive |= result.table[type].declaration == missing.declaration;
                    if (const auto use = writtenTypeApplications.find(type); use != writtenTypeApplications.end())
                        if (!first || use->second < *first) first = use->second;
                    if (const auto parents = typeApplicationParents.find(type); parents != typeApplicationParents.end())
                        pending.append_range(parents->second);
                }
                if (recursive && first) origins.emplace(site, *first);
            }
            // Keep dependent evaluation's failure cache and diagnostic slices intact until publication.
            const auto missingArgument = [](const Diagnostic& issue) {
                return issue.code == "type.deduction-missing" && issue.message == "Supply the missing compile-time argument.";
            };
            std::set<SourceRange> reported;
            std::erase_if(result.diagnostics, [&](const Diagnostic& issue) {
                return missingArgument(issue) && origins.contains(issue.range) && !reported.insert(issue.range).second;
            });
            for (auto& issue : result.diagnostics) {
                if (!missingArgument(issue)) continue;
                const auto origin = origins.find(issue.range);
                if (origin == origins.end()) continue;
                std::erase_if(issue.related, [](const DiagnosticRelated& note) { return note.message == "Instantiated here"; });
                issue.related.push_back({origin->second, "Instantiated here"});
            }
        }

        // A pointer or slice ends the by-value layout walk, but its element
        // will still be visited by the type table sweep. Keep that ancestry
        // across visits, counting only new instances of the same declaration.
        inline ID instantiateComponent(SemanticType shape, const TypeExpansion& expansion) {
            auto& table = result.table;
            if (const auto id = table.find(shape)) {
                recordTypeApplicationParent(*id, expansion.owner);
                return *id;
            }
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
            recordTypeApplicationParent(id, expansion.owner);
            return id;
        }

        inline bool growingLayout(ID ancestor, ID child) const {
            const auto& parent = result.table[ancestor];
            const auto& next = result.table[child];
            if (next.form != TypeForm::Nominal || parent.declaration != next.declaration || parent.parts.empty()
                || parent.parts == next.parts || !std::ranges::equal(parent.parts, next.parts, [&](ID from, ID to) {
                    return from == to || result.table.hasTypeArgument(to, from);
                })) return false;
            // A field may contain a different instance without generating it from the outer instance.
            for (auto origin = typeParents.find(child); origin != typeParents.end(); origin = typeParents.find(origin->second.owner))
                if (origin->second.owner == ancestor) return true;
            return false;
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

        inline ID selfPattern(ID owner) {
            if (current) {
                const auto found = constructedReceiverPatterns.find({current->source.file, current->declaration.index});
                if (found != constructedReceiverPatterns.end()) return found->second;
            }
            return ownerPattern(owner);
        }

        inline ID bindingPattern(const NameUse* entry, ID actual) {
            if (!entry || !entry->target.binding) return actual;
            const auto at = *entry->target.binding;
            const Site site{at.file, at.begin};
            if (entry->target.kind == "comptime-parameter") {
                const auto it = global.bindings.find(site);
                return it == global.bindings.end() ? inferred : it->second;
            }
            if (entry->target.kind == "pack")
                if (const auto it = global.bindings.find(site); it != global.bindings.end() && packParameters.contains(it->second))
                    return it->second;
            const auto& patterns = scope(at).bindingPatterns;
            const auto it = patterns.find(site);
            if (it == patterns.end()) return actual;
            if (entry->target.kind == "pack" && result.table[it->second].form == TypeForm::Pack)
                if (const auto element = selectedPackElement(*entry); element && *element < result.table[it->second].parts.size())
                    return result.table[it->second].parts[*element];
            return it->second;
        }

        inline ID elementPattern(ID pattern) const {
            const auto& parts = result.table[result.table.valueType(pattern)].parts;
            return parts.empty() ? deferred : result.table.valueType(parts.front());
        }

        using ConditionKey = std::tuple<FileID, std::size_t, std::optional<ID>, std::optional<ID>, std::vector<ID>>;
        struct EvaluatedCondition {
            std::optional<bool> value;
            bool failedTraitQuery = false;
            bool invalid = false;
            bool constantBranchFailure = false;
        };
        std::map<ConditionKey, EvaluatedCondition> evaluatedConditions;
        std::map<ConditionKey, std::size_t> activeConditions;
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
            if (recordMemoryLayouts && concreteType(value))
                if (const auto* declaration = identity(&name))
                    if (const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*declaration)); alias && alias->name)
                        result.layoutTypes[alias->name->at.source].insert(value);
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
        mutable std::vector<std::optional<bool>> dependentTypes;

        inline bool hasDependentType(ID id) const {
            if (id.index >= dependentTypes.size()) dependentTypes.resize(result.table.size());
            auto& cached = dependentTypes[id.index];
            if (!cached.has_value()) {
                const auto& shape = result.table[id];
                const auto dependent = [&](ID child) { return hasDependentType(child); };
                cached = shape.form == TypeForm::DependentType || (shape.form == TypeForm::Pack && shape.dependentExpression)
                    || std::ranges::any_of(shape.parts, dependent)
                    || std::ranges::any_of(shape.captures, dependent);
            }
            return *cached;
        }

        inline bool concreteType(ID id) const {
            if (id.index >= concreteTypes.size()) concreteTypes.resize(result.table.size());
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
            return result.table.hasTypeArgument(owner, argument);
        }

        inline bool voidOperand(FileID file, ExprID id) const {
            const auto& syntax = ast(file).exprs[ungroup(file, id).index].syntax;
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax))
                return interner.text(postfix->operation) == "!" && voidOperand(file, postfix->operand);
            const auto* literal = std::get_if<LiteralExpr>(&syntax);
            return literal && interner.text(literal->spelling) == "void";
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

        inline bool indexedReflection(FileID file, TypeOrExpr base) const {
            const auto* expr = std::get_if<ExprID>(&base);
            if (!expr) return false;
            const auto* subscript = std::get_if<IndexExpr>(&ast(file).exprs[ungroup(file, *expr).index].syntax);
            if (!subscript) return false;
            const auto* entry = operandName(file, subscript->operand);
            return entry && (entry->target.kind == "reflection" || entry->target.kind == "reflection-pack");
        }

        std::map<std::pair<DependentExpression, ID>, std::optional<ID>> evaluatedExpressions;
        struct DependentFailure {
            SourceRange at;
            std::string code;
            std::optional<SourceRange> use;
        };
        std::map<std::pair<DependentExpression, ID>, DependentFailure> dependentFailures;
        std::optional<SourceRange> dependentUse;
        std::optional<SourceRange> memberAliasUse;
        bool* expressionError = nullptr;

        inline void explainFailure() const {
            if (expressionError) *expressionError = true;
        }

        enum struct RequiredOperation { Value, Call, CallTarget, Condition, Iteration, Binding, Signature };
        using RequiredCheck = std::tuple<FileID, ASTCategory, std::size_t, RequiredOperation, std::optional<std::size_t>, ExpansionPath>;
        std::map<RequiredCheck, SourceRange> pendingChecks;
        bool checkingRuntime = false;
        bool speculative = false;
        bool unevaluated = false;

        enum struct ExpressionUse {
            Value,
            Consuming,
            Index,
            StructuralOperand,
            MutablePlace,
            Projection,
            Discarded,
            Callee
        };

        inline const DeclSyntax& syntaxOf(DeclarationRef ref) const {
            return ast(ref.file).decls[ref.declaration.index].syntax;
        }

        inline DeclarationRef declarationOf(ID id) const {
            const auto [file, index] = *result.table[id].declaration;
            return {file, DeclID{index}};
        }

        inline ExprID ungroup(FileID file, ExprID id) const {
            while (const auto* group = std::get_if<GroupExpr>(&ast(file).exprs[id.index].syntax)) id = group->expression;
            return id;
        }

        inline SourceRange bodyRange(FileID file, BodySyntax body) const {
            if (auto expr = std::get_if<ExprID>(&body)) return ast(file).exprs[expr->index].source;
            return ast(file).stmts[std::get<StmtID>(body).index].source;
        }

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