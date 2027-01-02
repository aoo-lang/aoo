#pragma once

#include "../syntax/CompilerIdentifiers.hpp"
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <llvm/ADT/STLFunctionalExtras.h>

#include "resolve/NameIndex.hpp"
#include "ConstantBranch.hpp"
#include "semanticTypes.hpp"

namespace AOO::Frontend {
    enum class RuntimePresence { None, Possible, Always };

    struct DefinitionRuntimeInputs {
        std::function<std::optional<RuntimePresence>(const NameUse&)> local;
        std::function<std::optional<bool>(ExprID)> boolean;
        std::function<RuntimePresence(ExprID, bool)> operation;
        bool allowStorageAddress = false;
    };

    struct DefinitionDependencies {
        std::set<std::pair<FileID, std::size_t>> bodies, bindings;
        std::map<FileID, std::vector<SourceRange>> guarded;
        std::map<FileID, std::vector<SourceRange>> packBodies;
        std::map<FileID, std::vector<SourceRange>> pendingControl;
        std::set<std::pair<FileID, std::size_t>> pendingMatches;
    };

    inline bool canSelectCompileTimeBranch(const ConditionHead& head, bool runtimeElseIf) {
        return !head.type && !runtimeElseIf;
    }

    inline bool mutablePostfix(std::string_view operation) {
        return operation == "!" || operation == "++" || operation == "--";
    }

    inline Diagnostic neverReturnsWarning(SourceRange at) {
        return {"flow.never-returns", "This function never returns normally. Consider declaring its return type as `^`.",
                at, {}, DiagnosticSeverity::Warning};
    }

    inline std::optional<Diagnostic> unreachableBranch(const AST& tree, BodySyntax body, bool condition) {
        auto at = std::visit([&](auto id) {
            if constexpr (std::is_same_v<decltype(id), StmtID>) return tree.stmts[id.index].source;
            else return tree.exprs[id.index].source;
        }, body);
        if (const auto* id = std::get_if<StmtID>(&body)) {
            if (const auto* block = std::get_if<BlockStmt>(&tree.stmts[id->index].syntax)) {
                if (block->hole || block->statements.empty()) return {};
                at.begin = tree.stmts[block->statements.front().index].source.begin;
                at.end = tree.stmts[block->statements.back().index].source.end;
            }
        }
        if (at.end <= at.begin) return {};
        return Diagnostic{"flow.unreachable", condition ? "Unreachable code. The condition is always true."
                                                       : "Unreachable code. The condition is always false.",
                          at, {}, DiagnosticSeverity::Warning};
    }

    // Inspect only facts that survive substitution. This walk never constructs
    // an instance, changes the typed tree, or supplies a stand-in type for T.
    class GenericBodyChecks {
    public:
        struct WrittenType { FileID file; TypeID id; };
        using ImplementationDefinitions = std::map<std::pair<FileID, std::size_t>, std::vector<DeclID>>;
        using ArgumentTypes = std::function<std::vector<std::optional<WrittenType>>(FileID, ExprID, const Arguments&)>;
        using EquivalentTypes = std::function<bool(FileID, const Parameter&, const Parameter&)>;
        using DuplicatesImplicitly = std::function<std::optional<bool>(FileID, TypeID)>;
        using IndependentOperand = std::function<std::vector<Diagnostic>(FileID, ExprID, std::optional<WrittenType>)>;
        using CompilerCondition = std::function<std::vector<Diagnostic>(FileID, ExprID)>;
        using InspectReflection = std::function<std::vector<Diagnostic>(FileID, TypeOrExpr, const std::vector<SourceRange>&)>;
        struct ValueBinding { TypeID written; std::optional<ExprID> initializer; };
        struct IteratorBinding { StmtID statement; const IteratorFor* head; };
        struct PayloadBinding { ExprID scrutinee; ExprID variant; };
        using DefinitionBinding = std::variant<ValueBinding, IteratorBinding, const ConditionHead*, PayloadBinding, const DestructuringStmt*>;
        using BindLocal = std::function<void(FileID, const SpelledName&, DefinitionBinding)>;
        struct PackIterations { bool unrolled = false; std::optional<std::size_t> count{}; bool dependentElement = false; };
        using CountPackIterations = std::function<PackIterations(FileID, ExprID)>;

    private:
        struct NoExpectedType {};
        struct PendingExpectedType {};
        using Expected = std::variant<NoExpectedType, PendingExpectedType, WrittenType>;
        using EvaluateCondition = std::function<std::optional<bool>(FileID, ExprID, bool)>;
        using EvaluateMatch = std::function<std::optional<SelectedMatch>(FileID, ExprID)>;
        using RuntimeInput = std::function<RuntimePresence(FileID, ExprID, const DefinitionRuntimeInputs&)>;
        using RuntimeOperation = std::function<RuntimePresence(FileID, ExprID, bool)>;
        using ParameterDependency = std::function<bool(SourceRange)>;
        using TypePack = std::function<bool(SourceRange)>;
        const NameIndex& index;
        const AST& tree;
        const std::map<FileID, FileNames>& allNames;
        const FileNames& names;
        const Interner& interner;
        using Exposures = std::map<std::pair<FileID, std::size_t>, std::vector<SourceRange>>;
        const Exposures& exposures;
        const ImplementationDefinitions& implementationDefinitions;
        const std::set<std::size_t>& variants;
        const EvaluateCondition& evaluateCondition;
        const EvaluateMatch& evaluateMatch;
        const RuntimeInput& runtimeInput;
        const RuntimeOperation& runtimeOperation;
        const ParameterDependency& parameterDependency;
        const TypePack& typePack;
        const ArgumentTypes& argumentTypes;
        const EquivalentTypes& equivalentTypes;
        const DuplicatesImplicitly& duplicatesImplicitly;
        const IndependentOperand& independentOperand;
        const CompilerCondition& compilerCondition;
        const InspectReflection& inspectReflection;
        const BindLocal& bindLocal;
        const CountPackIterations& countPackIterations;
        DefinitionDependencies& dependencies;
        std::vector<SourceRange> expansionRanges;
        std::vector<const NameUse*> localUses;
        bool selectedDeclaration = true;
        bool pendingPackLoop = false;
        bool unevaluated = false;
        std::optional<TypeID> returnType;
        FileBranches& checkedBranches;
        const std::set<std::pair<FileID, std::size_t>>& configurationConditions;
        std::vector<SourceRange>& configurationUnreachable;
        std::vector<Diagnostic>& diagnostics;
        std::vector<Diagnostic>& writes;

        enum class Flow { Next, Stops, ConfiguredStop, Pending };
        static inline bool stops(Flow flow) { return flow == Flow::Stops || flow == Flow::ConfiguredStop; }
        enum class Choice { Yes, No, Both, Pending };
        enum class RuntimeProof { Flow, Inherent, ComptimeArgument };
        struct Binding {
            std::optional<bool> immutable;
            bool live;
            bool scalar;
            RuntimePresence runtime;
            bool dependent;
            std::optional<TypeID> type;
            std::optional<bool> constant{};
            bool packVoided = false;
            bool dependentPackElement = false;
        };
        using Locals = std::map<std::size_t, Binding>;
        Locals locals;
        bool reachable = true;
        bool mayReturn = false;
        std::optional<SourceRange> loopPost;
        enum class Break { None, Local, Outer };
        Break loopExit = Break::None;

        inline void noteBreak(bool labeled) {
            // A labeled exit may bypass this loop. Conservatively propagate
            // it through all enclosing loops, unlike a plain inner break.
            if (labeled) loopExit = Break::Outer;
            else if (loopExit == Break::None) loopExit = Break::Local;
        }

        struct Pack {
            std::string_view kind;
            bool runtime = false;
            bool mutableElements = false;
            std::optional<SourceRange> types{};
            std::optional<TypeID> element{};
        };
        std::map<std::size_t, Pack> packs;

        inline ExprID ungroup(ExprID id) const {
            while (const auto* group = std::get_if<GroupExpr>(&tree.exprs[id.index].syntax)) id = group->expression;
            return id;
        }
        inline const NameUse* use(ExprID id) const {
            const auto& entries = names.expressions[id.index];
            return entries.empty() ? nullptr : &names.uses[entries.back()];
        }
        inline const NameUse* use(TypeID id) const {
            const auto& entries = names.types[id.index];
            return entries.empty() ? nullptr : &names.uses[entries.back()];
        }
        inline const NameUse* directName(TypeOrExpr id) const {
            if (const auto* expression = std::get_if<ExprID>(&id)) {
                const auto node = ungroup(*expression);
                const auto& syntax = tree.exprs[node.index].syntax;
                if (const auto* name = std::get_if<NameExpr>(&syntax); name && !name->arguments) return use(node);
                if (const auto* type = std::get_if<TypeOperandExpr>(&syntax)) return directName(type->type);
                return nullptr;
            }
            auto type = std::get<TypeID>(id);
            while (const auto* group = std::get_if<GroupType>(&tree.types[type.index].syntax)) type = group->type;
            const auto* name = std::get_if<NamedType>(&tree.types[type.index].syntax);
            return name && !name->arguments ? use(type) : nullptr;
        }
        inline const Pack* pack(const NameUse* name) const {
            if (!name || name->target.kind != "pack" || !name->target.binding) return nullptr;
            const auto it = packs.find(name->target.binding->begin);
            return it == packs.end() ? nullptr : &it->second;
        }
        inline void checkPackUse(const NameUse* name) {
            if (pack(name) && !name->expansion)
                diagnostics.push_back({"type.pack-use", "Expand, index, iterate or reflect this parameter pack.", name->range});
        }
        inline void checkIndex(const NameUse& packName, ExprID index) {
            if (pendingPackLoop) return;
            const auto id = ungroup(index);
            const auto* path = std::get_if<PathExpr>(&tree.exprs[id.index].syntax);
            if (!path || !path->segment.name || interner.text(path->segment.name->symbol) != "len") return;
            const auto* length = directName(path->base);
            const auto* source = pack(&packName);
            if (length && length->target.binding && (length->target.binding == packName.target.binding
                || (source && length->target.binding == source->types)))
                diagnostics.push_back({"type.pack-index", "This index equals the length of the pack and is out of range.", tree.exprs[id.index].source});
        }
        inline const NameUse* operandUse(TypeOrExpr operand) const {
            return std::visit([&](auto id) {
                if constexpr (std::is_same_v<decltype(id), ExprID>) return use(ungroup(id));
                else return use(id);
            }, operand);
        }
        inline void reflection(TypeOrExpr id, TypeOrExpr base) {
            if (!selectedDeclaration || pendingPackLoop) return;
            const auto* name = operandUse(base);
            if (!name || name->target.kind != "reflection-pack" || name->expansion) return;
            const auto at = std::visit([&](auto node) {
                if constexpr (std::is_same_v<decltype(node), ExprID>) return tree.exprs[node.index].source;
                else return tree.types[node.index].source;
            }, id);
            std::vector<SourceRange> enclosing;
            for (const auto frame : expansionRanges)
                if (frame.begin <= at.begin && at.end <= frame.end) enclosing.push_back(frame);
            for (auto& issue : inspectReflection(tree.file, id, enclosing))
                if (std::ranges::none_of(diagnostics, [&](const Diagnostic& other) {
                    return other.range == issue.range && other.code == issue.code;
                })) diagnostics.push_back(std::move(issue));
        }
        inline void checkPath(TypeOrExpr id, const PathSegment& segment, TypeOrExpr base) {
            reflection(id, base);
            const auto* name = directName(base);
            if (name && name->target.binding && segment.name) {
                const bool grouped = std::visit([&](auto node) {
                    if constexpr (std::is_same_v<decltype(node), ExprID>) return ungroup(node) != node;
                    else return std::holds_alternative<GroupType>(tree.types[node.index].syntax);
                }, base);
                if (const auto handle = names.reflectionBindings.find(name->target.binding->begin); handle != names.reflectionBindings.end()
                    && !(handle->second.kind == HandleKind::Variant && grouped)
                    && !reflectionHandleItem(handle->second.kind, interner.text(segment.name->symbol))) {
                    const auto word = interner.text(segment.name->symbol);
                    diagnostics.push_back({"type.handle-item", reflectionSpace(word) ? "A reflection handle has no namespace."
                        : "This " + std::string(handleKindName(handle->second.kind)) + " handle has no " + diagnosticCode(word) + " item.", segment.name->at.source});
                    return;
                }
            }
            if (!pack(name) || name->expansion) {
                if (std::holds_alternative<TypeID>(id) || (segment.name && interner.text(segment.name->symbol) == "type"))
                    walkUnevaluated(base);
                else walk(base);
            }
            else if (segment.name && interner.text(segment.name->symbol) != "len")
                diagnostics.push_back({"type.pack-item", "A parameter pack only has the item `len`.", segment.name->at.source});
            walk(segment);
        }
        inline TypeID elementType(TypeID type, bool* writable = nullptr) const {
            while (true) {
                const auto& syntax = tree.types[type.index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) type = group->type;
                else if (const auto* q = std::get_if<QualifierType>(&syntax); q && interner.text(q->qualifier) == "!") {
                    const auto* base = std::get_if<TypeID>(&q->type);
                    if (!base) return type;
                    if (writable) *writable = true;
                    type = *base;
                } else return type;
            }
        }
        inline void comptimeParameters(const std::optional<ComptimeParameterList>& parameters) {
            if (!parameters) return;
            for (const auto& param : parameters->items) if (param.name) {
                const auto site = param.name->at.source.begin;
                auto kind = param.category ? interner.text(*param.category) : "value";
                if (!param.category && param.pack && typePack(param.name->at.source)) kind = "type";
                if (param.pack) packs.emplace(site, Pack{kind});
            }
        }
        inline bool sameElementType(const Parameter& a, const Parameter& b) const {
            const auto* left = directName(elementType(*a.type));
            const auto* right = directName(elementType(*b.type));
            if (left && right) {
                if (left->target.identity && left->target.identity == right->target.identity) return true;
                if (left->target.binding && left->target.binding == right->target.binding) return true;
                if (left->target.status == NameStatus::Builtin && right->target.status == NameStatus::Builtin && left->name == right->name) return true;
            }
            return equivalentTypes(tree.file, a, b);
        }
        inline void checkRuntimePacks(const Parameters& params) {
            const Parameter* previous = nullptr;
            for (const auto& param : params.items) {
                if (!param.type || !param.pack) {
                    if (param.type) if (const auto* name = directName(elementType(*param.type)); pack(name)) checkPackUse(name);
                    previous = nullptr;
                    continue;
                }
                bool writable = false;
                const auto element = elementType(*param.type, &writable);
                const auto* name = directName(element);
                if (param.name) packs.emplace(param.name->at.source.begin, Pack{"value", true, writable, pack(name) ? name->target.binding : std::nullopt, param.type});
                if (const auto* source = pack(name); source && source->kind != "type" && source->kind != "enum")
                    diagnostics.push_back({"type.pack-kind", "A runtime parameter needs a pack of types as its element type.", name->range});
                if (previous && sameElementType(*previous, param))
                    diagnostics.push_back({"type.pack-adjacent", "Adjacent runtime packs cannot accept the same element type.", param.at.source});
                previous = &param;
            }
        }
        inline Binding* local(ExprID id) {
            id = ungroup(id);
            if (!std::holds_alternative<NameExpr>(tree.exprs[id.index].syntax)) return nullptr;
            const auto* name = use(id);
            if (!name || !name->target.binding) return nullptr;
            auto it = locals.find(name->target.binding->begin);
            return it == locals.end() ? nullptr : &it->second;
        }
        inline bool parameterType(std::optional<TypeID> written) const {
            const auto* type = written ? directName(elementType(*written)) : nullptr;
            return type && type->target.kind == "comptime-parameter";
        }

        // An unexpanded runtime pack has no concrete elements for the symbolic
        // type checker. Only use its declared element type for name lookup.
        inline bool dependentPackOperand(ExprID id) {
            id = ungroup(id);
            const auto& syntax = tree.exprs[id.index].syntax;
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax); prefix && interner.text(prefix->operation) == "dup")
                return dependentPackOperand(prefix->operand);
            const auto* subscript = std::get_if<IndexExpr>(&syntax);
            if (const auto* source = pack(directName(subscript ? subscript->operand : id)))
                return source->types || parameterType(source->element);
            const auto* binding = local(id);
            return binding && (binding->dependentPackElement || (pendingPackLoop && parameterType(binding->type)));
        }

        inline Expected operatorContext(ExprID peer) {
            if (dependentPackOperand(peer)) return NoExpectedType{};
            // A receiver written as T can supply its own method in place
            // of the trait method, including a different return type.
            if (const auto* call = std::get_if<CallExpr>(&tree.exprs[ungroup(peer).index].syntax)) {
                const auto* member = std::get_if<MemberExpr>(&tree.exprs[ungroup(call->callee).index].syntax);
                const auto* binding = member ? local(member->operand) : nullptr;
                if (binding && parameterType(binding->type)) return NoExpectedType{};
            }
            return PendingExpectedType{};
        }

        inline Expected expectedType(std::optional<TypeID> id) const {
            return id ? Expected{WrittenType{tree.file, *id}} : Expected{NoExpectedType{}};
        }

        inline bool couldBeVariant(Symbol name, WrittenType written) const {
            const auto knownVariant = variants.contains(name.index);
            const auto [file, id] = written;
            const auto& fileNames = allNames.at(file);
            const auto& syntax = index.files.at(file)->ast.types[id.index].syntax;
            if (const auto* group = std::get_if<GroupType>(&syntax)) return couldBeVariant(name, {file, group->type});
            if (const auto* q = std::get_if<QualifierType>(&syntax)) {
                const auto* base = std::get_if<TypeID>(&q->type);
                return interner.text(q->qualifier) == "!" && (base ? couldBeVariant(name, {file, *base}) : knownVariant);
            }
            if (std::holds_alternative<BuiltinType>(syntax)) return false;
            if (std::holds_alternative<NamedType>(syntax) || std::holds_alternative<PathType>(syntax)) {
                const auto& refs = fileNames.types[id.index];
                if (refs.empty()) return knownVariant;
                const auto& target = fileNames.uses[refs.back()].target;
                if (target.status == NameStatus::Builtin || target.kind == "comptime-parameter") return false;
                if (target.identity) {
                    if (const auto* ref = std::get_if<DeclarationRef>(&*target.identity)) {
                        if (auto members = index.members.find({ref->file, ref->declaration.index}); members != index.members.end()) {
                            if (!members->second.enumeration) return false;
                            if (!members->second.completeBody) return true;
                            const auto variant = members->second.names.find(name);
                            return variant != members->second.names.end() && variant->second.kind == "variant";
                        }
                    }
                }
                return knownVariant;
            }
            return knownVariant && (std::holds_alternative<TypeOf>(syntax) || std::holds_alternative<ErrorType>(syntax));
        }

        inline void unknown(const NameUse* name, Expected expected = NoExpectedType{}) {
            if (!selectedDeclaration || !name || !name->name || name->target.status != NameStatus::None) return;
            // Only the expected enum can supply an unqualified constructor.
            // With a dependent context, lack of any candidate is still conclusive.
            if (const auto* written = std::get_if<WrittenType>(&expected)) {
                const auto* query = written->file == tree.file ? std::get_if<TypeOf>(&tree.types[written->id.index].syntax) : nullptr;
                if ((!query || !dependentPackOperand(query->expression)) && couldBeVariant(*name->name, *written)) return;
            } else if (!std::holds_alternative<NoExpectedType>(expected) && variants.contains(name->name->index)) return;
            diagnostics.push_back({"type.unknown-name",
                "No binding for " + diagnosticCode(interner.text(*name->name)) + " in this context.", name->range});
        }
        inline std::optional<bool> foldBool(ExprID id) const {
            id = ungroup(id);
            const auto& s = tree.exprs[id.index].syntax;
            if (const auto* op = std::get_if<PrefixExpr>(&s); op && interner.text(op->operation) == "!") {
                if (const auto value = foldBool(op->operand)) return !*value;
                return {};
            }
            if (const auto* op = std::get_if<BinaryExpr>(&s)) {
                const auto operation = interner.text(op->operation);
                if (operation == "&&" || operation == "||") if (auto left = foldBool(op->left)) {
                    if (*left == (operation == "||")) return left;
                    return foldBool(op->right);
                }
            }
            if (const auto* branch = std::get_if<IfExpr>(&s); branch && !branch->head.type) {
                if (const auto selected = foldBool(branch->head.condition)) {
                    const auto& body = *selected ? branch->thenBranch : branch->otherwise;
                    if (const auto* expr = std::get_if<ExprID>(&body)) return foldBool(*expr);
                }
            }
            const auto* name = use(id);
            if (name && name->target.binding && std::holds_alternative<NameExpr>(s)) {
                const auto it = locals.find(name->target.binding->begin);
                if (it != locals.end() && (!it->second.live || it->second.constant))
                    return it->second.live ? it->second.constant : std::nullopt;
            }
            return evaluateCondition(tree.file, id, !dependsOnParameter(tree.exprs[id.index].source));
        }
        inline RuntimePresence operationPresence(ExprID id, bool condition) const {
            if (dependsOnParameter(tree.exprs[id.index].source)) {
                const auto* name = condition ? directName(id) : nullptr;
                if (!name || name->target.status != NameStatus::Local || !name->target.binding) return RuntimePresence::None;
            }
            return runtimeOperation(tree.file, id, condition);
        }
        inline RuntimePresence runtime(ExprID id, bool condition = false, RuntimeProof proof = RuntimeProof::Flow) const {
            const DefinitionRuntimeInputs inputs{[&](const NameUse& use) -> std::optional<RuntimePresence> {
                if (const auto* p = pack(&use)) return p->runtime ? RuntimePresence::Always : RuntimePresence::None;
                if (!use.target.binding || use.target.binding->file != tree.file) return {};
                const auto found = locals.find(use.target.binding->begin);
                if (found == locals.end()) return {};
                const auto& binding = found->second;
                return binding.immutable == false || (proof == RuntimeProof::Flow && !binding.live) ? RuntimePresence::Always : binding.runtime;
            }, [&](ExprID test) { return foldBool(test); }, [&](ExprID expr, bool condition) { return operationPresence(expr, condition); },
                proof == RuntimeProof::ComptimeArgument};
            const auto presence = runtimeInput(tree.file, id, inputs);
            return condition && presence != RuntimePresence::Always ? std::max(presence, operationPresence(id, true)) : presence;
        }
        inline std::optional<bool> knownBool(ExprID id) const {
            return runtime(id, true) == RuntimePresence::None ? foldBool(id) : std::nullopt;
        }
        inline bool dependsOnParameter(SourceRange at) const {
            if (parameterDependency(at)) return true;
            const auto first = std::ranges::lower_bound(localUses, at.begin, {}, [](const NameUse* use) { return use->range.begin; });
            for (auto use = first; use != localUses.end() && (*use)->range.begin < at.end; ++use) {
                if ((*use)->target.kind == "type-dependent" || (*use)->target.kind == "receiver") return true;
                if (const auto found = locals.find((*use)->target.binding->begin); found != locals.end() && found->second.dependent) return true;
            }
            return false;
        }
        inline Choice conditionChoice(ExprID id) const {
            const auto input = runtime(id, true);
            if (input == RuntimePresence::Always) return Choice::Both;
            if (input == RuntimePresence::None) if (const auto value = foldBool(id)) return *value ? Choice::Yes : Choice::No;
            return Choice::Pending;
        }
        inline bool pendingCondition(ExprID id) const {
            return dependsOnParameter(tree.exprs[id.index].source) && conditionChoice(id) == Choice::Pending;
        }
        inline Choice choice(const ConditionHead& head, bool runtimeElseIf) {
            return canSelectCompileTimeBranch(head, runtimeElseIf) ? conditionChoice(head.condition) : Choice::Both;
        }

        inline bool copyScalar(TypeID id) const {
            const auto& syntax = tree.types[id.index].syntax;
            if (const auto* group = std::get_if<GroupType>(&syntax)) return copyScalar(group->type);
            if (const auto* q = std::get_if<QualifierType>(&syntax)) {
                const auto op = interner.text(q->qualifier);
                const auto* base = std::get_if<TypeID>(&q->type);
                return op == "*" || ((op == "?" || op == "!") && base && copyScalar(*base));
            }
            const auto& refs = names.types[id.index];
            return std::holds_alternative<NamedType>(syntax) && !refs.empty()
                && names.uses[refs.back()].target.status == NameStatus::Builtin;
        }

        inline void bind(const std::optional<SpelledName>& name, TypeID id, std::optional<ExprID> initializer = {},
                         RuntimePresence input = RuntimePresence::None) {
            if (!name) return;
            while (const auto* group = std::get_if<GroupType>(&tree.types[id.index].syntax)) id = group->type;
            const auto& type = tree.types[id.index].syntax;
            const auto* q = std::get_if<QualifierType>(&type);
            const bool writable = q && interner.text(q->qualifier) == "!";
            const auto& refs = names.types[id.index];
            const auto* target = refs.empty() ? nullptr : &names.uses[refs.back()].target;
            const auto immutable = target && (target->kind == "comptime-parameter" || target->status == NameStatus::None)
                ? std::nullopt : std::optional{!writable};
            const bool scalar = copyScalar(id);
            const auto readsRuntime = initializer ? std::max(input, runtime(*initializer)) : input;
            const auto value = !writable && initializer && readsRuntime == RuntimePresence::None ? foldBool(*initializer) : std::nullopt;
            const bool dependent = dependsOnParameter(tree.types[id.index].source)
                || (initializer && dependsOnParameter(tree.exprs[initializer->index].source));
            const auto* builtin = std::get_if<BuiltinType>(&tree.types[elementType(id).index].syntax);
            const bool packElement = initializer && builtin && interner.text(builtin->spelling) == "auto" && dependentPackOperand(*initializer);
            locals[name->at.source.begin] = {immutable, true, scalar, readsRuntime, dependent, id, value, false, packElement};
            if (dependent) dependencies.bindings.emplace(tree.file, name->at.source.begin);
            if (selectedDeclaration && !pendingPackLoop) bindLocal(tree.file, *name, ValueBinding{id, initializer});
        }
        inline void bindInput(const std::optional<SpelledName>& name, std::optional<TypeID> written, ExprID source,
                              DefinitionBinding binding, bool unrolled = false, bool writable = false, bool known = false) {
            if (!name) return;
            if (written) elementType(*written, &writable);
            const bool dependent = unrolled || dependsOnParameter(tree.exprs[source.index].source)
                || (written && dependsOnParameter(tree.types[written->index].source));
            if (dependent) dependencies.bindings.emplace(tree.file, name->at.source.begin);
            locals[name->at.source.begin] = {!writable, true, written && copyScalar(*written),
                unrolled || known ? RuntimePresence::None : RuntimePresence::Always, dependent, written};
            if (selectedDeclaration && !pendingPackLoop && !unrolled) bindLocal(tree.file, *name, binding);
        }
        inline void write(ExprID operand, SourceRange at) {
            if (unevaluated) return;
            auto* b = local(operand);
            if (!b) return; // Projections such as *p require the substituted type.
            const auto* name = use(ungroup(operand));
            // The incoming ownership state of an outer binding in `post`
            // is computed by MIR from both fallthrough and `continue`.
            const bool checkedByLoop = loopPost && name->target.binding && name->target.binding->begin < loopPost->begin;
            if (b->immutable == true && b->live && !checkedByLoop) {
                writes.push_back({"own.immutable", diagnosticCode(interner.text(*name->name)) +
                    " cannot be modified through an immutable place.", at});
            }
            b->live = true;
            b->constant.reset();
        }
        static inline void merge(Locals& left, const Locals& right) {
            for (auto& [site, value] : left) {
                const auto it = right.find(site);
                value.live &= it != right.end() && it->second.live;
                value.packVoided &= it != right.end() && it->second.packVoided;
                if (!value.live || value.constant != it->second.constant) value.constant.reset();
            }
        }

        // The resolver has already identified each occurrence by its binding
        // site. Names in an unselected arm must not be inspected as ordinary uses.
        template<typename T>
        inline void walk(const T& value) {
            if constexpr (requires { value.visitFields([](auto, const auto&) {}); })
                value.visitFields([&](std::string_view field, const auto& item) {
                    if (field != "errors") walk(item);
                });
        }
        template<typename T> inline void walk(const std::optional<T>& value) { if (value) walk(*value); }
        template<typename T> inline void walk(const std::vector<T>& values) { for (const auto& value : values) walk(value); }
        template<typename... T> inline void walk(const std::variant<T...>& value) {
            std::visit([&](const auto& item) { walk(item); }, value);
        }
        inline void walk(const ErrorSyntax&) {}
        inline void walk(const SpelledName&) {}
        inline void walk(StmtID id) { statement(id); }
        inline void walkUnevaluated(TypeOrExpr operand) {
            const auto previous = std::exchange(unevaluated, true);
            walk(operand);
            unevaluated = previous;
        }
        inline bool checkDefinition(SourceRange at) const {
            return selectedDeclaration && !pendingPackLoop && !index.files.at(tree.file)->hasError(at);
        }
        inline void failConstant(ExprID id, Diagnostic diagnostic) {
            const auto block = constantBranch(tree, id, [&](ExprID test) { return knownBool(test); },
                [&](ExprID match) { return evaluateMatch(tree.file, match); });
            diagnostics.push_back(constantBranchDiagnostic(std::move(diagnostic), block));
        }
        inline void requireConstant(ExprID id, RuntimeProof proof, std::string_view code, std::string_view message) {
            const auto at = tree.exprs[id.index].source;
            if (checkDefinition(at) && runtime(id, false, proof) == RuntimePresence::Always)
                failConstant(id, {std::string(code), std::string(message), at});
        }
        inline void walk(TypeID id) {
            const auto& s = tree.types[id.index].syntax;
            if (std::holds_alternative<NamedType>(s)) {
                unknown(use(id));
                checkPackUse(use(id));
            }
            if (const auto* path = std::get_if<PathType>(&s)) return checkPath(id, path->segment, path->base);
            if (const auto* query = std::get_if<TypeOf>(&s)) return walkUnevaluated(query->expression);
            if (const auto* array = std::get_if<ArrayType>(&s)) {
                if (array->length) reflection(id, array->element);
                if (const auto* name = directName(array->element); pack(name) && !name->expansion) {
                    if (array->length) {
                        checkIndex(*name, *array->length);
                        return walk(*array->length);
                    }
                    diagnostics.push_back({"type.pack-index", "A parameter pack needs a concrete index.", tree.types[id.index].source});
                    return;
                }
                if (array->length) requireConstant(*array->length, RuntimeProof::Inherent,
                    "type.array-length", "An array length must be known at compile time.");
            }
            if (const auto* slice = std::get_if<SliceType>(&s)) {
                if (const auto* name = directName(slice->element); pack(name) && !name->expansion) {
                    diagnostics.push_back({"type.pack-index", "A parameter pack cannot be sliced.", tree.types[id.index].source});
                    return;
                }
            }
            walk(s);
        }
        inline void walk(DeclID id) {
            const auto& syntax = tree.decls[id.index].syntax;
            if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                comptimeParameters(alias->parameters);
                return walk(alias->target);
            }
            const auto* variables = std::get_if<VariableDecl>(&syntax);
            if (!variables) return;
            walk(variables->type);
            for (const auto& item : variables->declarators) {
                if (item.comptimeParameters) continue;
                walk(item.initializer, expectedType(variables->type));
                bind(item.name, variables->type, item.initializer);
            }
        }
        inline void walk(const Capture& capture) {
            walk(capture.type);
            if (capture.initializer) walk(*capture.initializer, expectedType(capture.type));
        }
        inline void walk(const InitializerItem& item) {
            if (item.value) walk(*item.value, PendingExpectedType{});
            walk(item.repeat);
        }
        inline void walk(const OperandPattern& pattern) { walk(pattern.expression, PendingExpectedType{}); }
        inline void walk(PatternID id) { walk(tree.patterns[id.index].syntax); }
        inline void walk(const ComptimeArgumentList& list) {
            bool named = false;
            for (const auto& item : list.items) {
                if (const auto* argument = std::get_if<ComptimeArgument>(&item)) {
                    named |= argument->name.has_value();
                    if (named && argument->expansion)
                        diagnostics.push_back({"type.positional-argument-order", "Positional arguments must precede named arguments.", argument->at.source});
                }
                walk(item);
            }
        }
        inline void walk(const ComptimeArgument& arg) {
            if (!arg.value) return;
            if (const auto* expr = std::get_if<ExprID>(&*arg.value)) {
                requireConstant(*expr, RuntimeProof::ComptimeArgument, "type.comptime-value", "The argument must be known at compile time.");
                walk(*expr, PendingExpectedType{});
            }
            else walk(std::get<TypeID>(*arg.value));
        }
        inline void checkCompilerCondition(const Arguments& args) {
            const auto condition = args.items.empty() ? std::nullopt : args.items.front().value;
            if (checkDefinition(args.at.source)) {
                if (std::ranges::any_of(args.items, [](const auto& item) { return item.name.has_value(); })) {
                    diagnostics.push_back({"type.compiler-message", "A compiler diagnostic takes only positional arguments.", args.at.source});
                } else if (!condition || args.items.front().expansion) {
                    diagnostics.push_back({"type.compiler-condition", "Supply a compile-time known condition.", args.at.source});
                } else {
                    const auto at = tree.exprs[condition->index].source;
                    auto typeIssues = dependsOnParameter(at) ? std::vector<Diagnostic>{} : compilerCondition(tree.file, *condition);
                    if (!typeIssues.empty()) diagnostics.append_range(std::move(typeIssues));
                    else if (runtime(*condition, true, RuntimeProof::Inherent) == RuntimePresence::Always)
                        failConstant(*condition, {"type.compiler-condition", "The condition must be known at compile time.", at});
                }
            }
            walk(condition);
        }
        inline void checkExpansionMarker(ExprID callee, const Arguments& args, std::size_t argument) {
            const auto& arg = args.items[argument];
            if (!arg.expansion || !arg.value) return;
            auto operand = ungroup(*arg.value);
            bool granted = false;
            bool moved = false;
            const auto& syntax = tree.exprs[operand.index].syntax;
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax); postfix && interner.text(postfix->operation) == "!") {
                granted = true;
                operand = postfix->operand;
            } else if (const auto* prefix = std::get_if<PrefixExpr>(&syntax); prefix && interner.text(prefix->operation) == "~") {
                moved = true;
                operand = prefix->operand;
            }
            const auto* source = pack(directName(operand));
            if (!source || !source->runtime) return;
            const auto* called = use(callee);
            if (!called || !called->target.identity) return;
            const auto* ref = std::get_if<DeclarationRef>(&*called->target.identity);
            if (!ref) return;
            const auto& ast = index.files.at(ref->file)->ast;
            const auto* fn = std::get_if<FunctionDecl>(&ast.decls[ref->declaration.index].syntax);
            if (!fn) return;
            const auto& params = fn->parameters.items;
            const auto named = std::ranges::find_if(args.items, [](const Argument& item) { return item.name.has_value(); });
            const auto findParameter = [&](Symbol name) {
                return std::ranges::find_if(params, [&](const Parameter& param) { return param.name && param.name->symbol == name; });
            };
            auto target = params.end();
            if (arg.name) target = findParameter(arg.name->symbol);
            else {
                // An expansion following a fixed prefix maps to the sole pack
                // only if no other expansion or optional tail can take elements.
                const auto positional = static_cast<std::size_t>(named - args.items.begin());
                if (std::ranges::count_if(args.items.begin(), named, &Argument::expansion) != 1) return;
                auto limit = params.end();
                for (auto it = named; it != args.items.end(); ++it)
                    if (it->name) limit = std::min(limit, findParameter(it->name->symbol));
                if (argument >= static_cast<std::size_t>(limit - params.begin())) return;
                target = params.begin() + argument;
                if (std::ranges::any_of(params.begin(), target, [](const Parameter& param) { return param.pack || param.receiver; })
                    || std::ranges::any_of(target + 1, limit, [](const Parameter& param) { return param.pack || !param.defaults.empty(); })
                    || positional - argument != static_cast<std::size_t>(limit - target)) return;
            }
            if (target == params.end() || !target->pack || !target->type) return;
            const auto& param = *target;
            if (param.transfer) {
                if (moved) return;
                auto copy = duplicatesImplicitly(ref->file, *param.type);
                if (!copy && source->element) copy = duplicatesImplicitly(tree.file, *source->element);
                if (copy == false)
                    diagnostics.push_back({"own.missing-void-marker", "Write `~` before each pack element passed to a consuming parameter.", arg.at.source});
                return;
            }
            auto type = *param.type;
            while (const auto* group = std::get_if<GroupType>(&ast.types[type.index].syntax)) type = group->type;
            const auto* qualifier = std::get_if<QualifierType>(&ast.types[type.index].syntax);
            const bool writable = qualifier && interner.text(qualifier->qualifier) == "!";
            if (granted != writable)
                diagnostics.push_back({"own.view-marker", writable
                    ? "Write `...args!` to pass a mutable view of each pack element."
                    : "Remove the element's `!` to pass an immutable view.", arg.at.source});
        }
        inline PackIterations iteratorIterations(const IteratorFor& loop) {
            walk(loop.type);
            auto iterable = ungroup(loop.iterable);
            bool writable = false;
            bool transfer = false;
            const auto& syntax = tree.exprs[iterable.index].syntax;
            if (const auto* op = std::get_if<PostfixExpr>(&syntax); op && interner.text(op->operation) == "!") {
                writable = true;
                iterable = ungroup(op->operand);
            } else if (const auto* op = std::get_if<PrefixExpr>(&syntax); op && interner.text(op->operation) == "~") {
                transfer = true;
                iterable = ungroup(op->operand);
            }
            const auto* name = use(iterable);
            const Pack reflection{"value"};
            const auto* source = name && name->target.kind == "reflection-pack" ? &reflection : pack(directName(iterable));
            if (!source) {
                walk(loop.iterable);
                if (selectedDeclaration && !pendingPackLoop && name && name->target.kind == "member"
                    && name->name && index.fieldPackNames.contains(*name->name))
                    return countPackIterations(tree.file, iterable);
                return {};
            }
            if (source == &reflection) walk(iterable);
            const auto kind = loop.category ? interner.text(*loop.category) : "value";
            const auto check = [&](std::string_view code, std::string_view message) {
                diagnostics.push_back({std::string(code), std::string(message), loop.at.source});
            };
            bool bindingMutable = false;
            if (loop.type) elementType(*loop.type, &bindingMutable);
            if (kind != source->kind && !(kind == "type" && source->kind == "enum"))
                check("type.pack-kind", "The loop variable must have the kind of the pack's elements.");
            else if (transfer) check("type.pack-iteration", "A loop cannot void its pack.");
            else if ((writable || bindingMutable) && (!source->runtime || !source->mutableElements))
                check("type.pack-iteration", "The pack does not grant mutable access to its elements.");
            else if (bindingMutable && !writable)
                check("type.pack-iteration", "A mutable loop variable needs `!` on the pack.");
            if (source == &reflection && selectedDeclaration && !pendingPackLoop)
                return countPackIterations(tree.file, iterable);
            return {true};
        }
        inline void walkUnwrap(const UnwrapHandler& handler, ExprID operand) {
            if (reachable && handler.action) {
                mayReturn |= interner.text(*handler.action) == "return";
                if (interner.text(*handler.action) == "break") noteBreak(handler.label.has_value());
            }
            if (handler.value) walk(*handler.value, PendingExpectedType{});
            if (handler.match) matchArms(*handler.match, operand, PendingExpectedType{});
            walk(handler.block);
        }

        inline void walk(ExprID id, Expected expected = NoExpectedType{}, bool runtimeElseIf = false) {
            const auto& node = tree.exprs[id.index];
            const auto& s = node.syntax;
            const auto* written = std::get_if<WrittenType>(&expected);
            const auto* binding = std::holds_alternative<NameExpr>(s) ? use(id) : nullptr;
            const bool literal = std::holds_alternative<LiteralExpr>(s) || (binding && binding->target.kind == "literal");
            const auto literalExpected = selectedDeclaration && written && literal
                ? std::optional{*written} : std::nullopt;
            diagnostics.append_range(independentOperand(tree.file, id, literalExpected));
            if (const auto* group = std::get_if<GroupExpr>(&s)) {
                walk(group->expression, expected);
            } else if (const auto* name = std::get_if<NameExpr>(&s)) {
                if (selectedDeclaration && name->compiler && name->name && !index.files.at(tree.file)->hasError(node.source)) {
                    const auto word = interner.text(name->name->symbol);
                    // Namespace roots are examined by their enclosing paths; unavailable paths are single name nodes.
                    if (std::ranges::none_of(compilerIdentifiers, [&](const auto& item) { return item.root == word; }))
                        diagnostics.push_back({"type.compiler-item", "The compiler does not provide " + diagnosticCode(word) + " in this form.", node.source});
                }
                unknown(use(id), expected);
                checkPackUse(use(id));
                if (!unevaluated && reachable && checkDefinition(node.source))
                    if (const auto* b = local(id); b && b->packVoided)
                        diagnostics.push_back({"own.use-void", "This pack element has been voided at this place.", node.source});
                walk(name->arguments);
                // Reading an aggregate can transfer ownership. Do not assume
                // it is still live until the concrete ownership pass has run.
                if (!unevaluated) if (auto* b = local(id); b && !b->scalar) b->live = false;
            } else if (const auto* a = std::get_if<AssignmentExpr>(&s)) {
                // A direct assignment target cannot denote a contextual variant.
                if (std::holds_alternative<NameExpr>(tree.exprs[ungroup(a->left).index].syntax)) {
                    unknown(use(ungroup(a->left)));
                    checkPackUse(use(ungroup(a->left)));
                } else walk(a->left);
                auto* lhs = local(a->left);
                const auto op = interner.text(a->operation);
                const bool same = lhs && lhs == local(a->right) && op == "=";
                if (!same) {
                    auto rhs = operatorContext(a->left);
                    if (op == "=" || op == ":=") rhs = lhs ? expectedType(lhs->type) : Expected{PendingExpectedType{}};
                    walk(a->right, rhs);
                    write(a->left, node.source);
                }
            } else if (const auto* op = std::get_if<BinaryExpr>(&s)) {
                const auto operation = interner.text(op->operation);
                const bool logical = operation == "&&" || operation == "||";
                if (logical && pendingCondition(op->left)) dependencies.pendingControl[tree.file].push_back(node.source);
                if (logical) walk(*op);
                else {
                    walk(op->left, operatorContext(op->right));
                    walk(op->right, operatorContext(op->left));
                }
            } else if (const auto* fold = std::get_if<FoldExpr>(&s)) {
                const auto operation = interner.text(fold->operation);
                if ((operation == "&&" || operation == "||") && dependsOnParameter(node.source))
                    dependencies.pendingControl[tree.file].push_back(node.source);
                walk(*fold);
            } else if (const auto* compare = std::get_if<ComparisonExpr>(&s)) {
                const auto operand = [&](const TypeOrExpr& value, const TypeOrExpr& other) {
                    const auto* peer = std::get_if<ExprID>(&other);
                    if (const auto* expression = std::get_if<ExprID>(&value))
                        walk(*expression, peer ? operatorContext(*peer) : Expected{PendingExpectedType{}});
                    else walk(value);
                };
                operand(compare->left, compare->right);
                operand(compare->right, compare->left);
            } else if (const auto* prefix = std::get_if<PrefixExpr>(&s)) {
                const auto op = interner.text(prefix->operation);
                walk(prefix->operand, op == "dup" ? expected : Expected{NoExpectedType{}});
                if (!unevaluated && op == "~") if (auto* b = local(prefix->operand)) b->live = false;
            } else if (const auto* op = std::get_if<PostfixExpr>(&s)) {
                const auto operand = ungroup(op->operand);
                if (mutablePostfix(interner.text(op->operation)) && std::holds_alternative<NameExpr>(tree.exprs[operand.index].syntax)) {
                    unknown(use(operand));
                    checkPackUse(use(operand));
                    walk(std::get<NameExpr>(tree.exprs[operand.index].syntax).arguments);
                    write(op->operand, node.source);
                } else walk(op->operand);
            } else if (const auto* call = std::get_if<CallExpr>(&s)) {
                const auto callee = ungroup(call->callee);
                const auto* compiler = std::get_if<NameExpr>(&tree.exprs[callee.index].syntax);
                if (compiler && compiler->compiler && compiler->name) {
                    const auto* directive = compilerIdentifier(interner.text(compiler->name->symbol));
                    if (directive && compilerDiagnostic(directive->arguments)) {
                        if (directive->arguments == CompilerArguments::ConditionAndMessage)
                            checkCompilerCondition(call->arguments);
                        return;
                    }
                }
                const bool bare = std::holds_alternative<NameExpr>(tree.exprs[callee.index].syntax);
                walk(call->callee, bare ? expected : Expected{NoExpectedType{}});
                const auto types = argumentTypes(tree.file, callee, call->arguments);
                const auto* member = std::get_if<MemberExpr>(&tree.exprs[callee.index].syntax);
                const bool dependentMethod = member && dependentPackOperand(member->operand);
                bool named = false;
                for (std::size_t n = 0; n < call->arguments.items.size(); ++n) {
                    const auto& arg = call->arguments.items[n];
                    named |= arg.name.has_value();
                    if (named && arg.expansion)
                        diagnostics.push_back({"type.positional-argument-order", "Positional arguments must precede named arguments.", arg.at.source});
                    if (!arg.value) continue;
                    const auto expectation = n < types.size() && types[n]
                        ? Expected{*types[n]} : Expected{PendingExpectedType{}};
                    checkExpansionMarker(callee, call->arguments, n);
                    walk(*arg.value, dependentMethod ? Expected{NoExpectedType{}} : expectation);
                }
            } else if (const auto* subscript = std::get_if<IndexExpr>(&s)) {
                if (dependsOnParameter(tree.exprs[subscript->index.index].source) && runtime(subscript->index) != RuntimePresence::Always)
                    dependencies.pendingControl[tree.file].push_back(node.source);
                reflection(id, subscript->operand);
                const auto* name = directName(subscript->operand);
                if (pack(name) && !name->expansion) {
                    if (subscript->slice)
                        diagnostics.push_back({"type.pack-index", "A parameter pack cannot be sliced.", node.source});
                    else checkIndex(*name, subscript->index);
                } else walk(subscript->operand);
                walk(subscript->index, operatorContext(subscript->operand));
            } else if (const auto* path = std::get_if<PathExpr>(&s)) checkPath(id, path->segment, path->base);
            else if (const auto* match = std::get_if<MatchExpr>(&s)) {
                auto subject = match->scrutinee;
                if (const auto* prefix = std::get_if<PrefixExpr>(&tree.exprs[ungroup(subject).index].syntax);
                    prefix && interner.text(prefix->operation) == "~") subject = prefix->operand;
                const auto input = runtime(subject);
                const auto selected = input == RuntimePresence::None && !pendingPackLoop ? evaluateMatch(tree.file, id) : std::nullopt;
                const bool pending = !selected && input != RuntimePresence::Always && (dependsOnParameter(tree.exprs[subject.index].source)
                    || std::ranges::any_of(match->body.arms, [&](const MatchArm& arm) {
                        return std::ranges::any_of(arm.patterns, [&](PatternID pattern) {
                            return dependsOnParameter(tree.patterns[pattern.index].source);
                        });
                    }));
                const auto* viewed = subject == match->scrutinee ? local(subject) : nullptr;
                const bool wasLive = viewed && viewed->live;
                walk(match->scrutinee);
                if (viewed) if (auto* binding = local(subject)) binding->live = wasLive;
                const auto* grant = std::get_if<PostfixExpr>(&tree.exprs[ungroup(match->scrutinee).index].syntax);
                const bool writable = grant && interner.text(grant->operation) == "!";
                if (pending) {
                    dependencies.pendingMatches.emplace(tree.file, id.index);
                    dependencies.pendingControl[tree.file].push_back(node.source);
                }
                matchArms(match->body, match->scrutinee, expected, writable, selected, pending);
            } else if (const auto* unwrap = std::get_if<UnwrapExpr>(&s)) {
                walk(unwrap->operand);
                walkUnwrap(unwrap->handler, unwrap->operand);
            } else if (const auto* branch = std::get_if<IfExpr>(&s)) {
                branches(branch->head, branch->thenBranch, branch->otherwise, runtimeElseIf, expected);
            } else if (const auto* lambda = std::get_if<LambdaExpr>(&s)) {
                walk(lambda->captures);
                auto saved = locals;
                const auto outer = std::exchange(reachable, true);
                const auto outerReturn = std::exchange(mayReturn, false);
                const auto outerBreak = std::exchange(loopExit, Break::None);
                for (const auto& capture : lambda->captures.items)
                    if (capture.type) bind(capture.name, *capture.type, capture.initializer, RuntimePresence::Always);
                parameters(lambda->parameters);
                const auto outerResult = std::exchange(returnType, lambda->result);
                arm(lambda->body, expectedType(returnType));
                returnType = outerResult;
                reachable = outer;
                mayReturn = outerReturn;
                loopExit = outerBreak;
                locals = std::move(saved);
            } else walk(s);
        }

        inline void matchArms(const MatchBody& match, ExprID scrutinee, Expected expected, bool writable = false,
            std::optional<SelectedMatch> selected = {}, bool pending = false) {
            const bool runtimeArms = !selected && !pending;
            auto before = runtimeArms ? locals : Locals{};
            auto merged = before;
            for (std::size_t i = 0; i < match.arms.size(); ++i) {
                const auto& item = match.arms[i];
                const auto range = std::visit([&](auto id) {
                    if constexpr (std::is_same_v<decltype(id), StmtID>) return tree.stmts[id.index].source;
                    else return tree.exprs[id.index].source;
                }, item.body);
                if (pending || (selected && selected->arm != i)) {
                    dependencies.guarded[tree.file].push_back(range);
                    if (selectedDeclaration) checkedBranches.mark(range, false);
                    auto use = std::ranges::lower_bound(localUses, range.begin, {}, [](const NameUse* name) { return name->range.begin; });
                    if (pending) for (; use != localUses.end() && (*use)->range.begin < range.end; ++use) {
                        if ((*use)->target.binding) if (auto binding = locals.find((*use)->target.binding->begin); binding != locals.end())
                            binding->second.live = false;
                    }
                    continue;
                }
                if (selected && selectedDeclaration) checkedBranches.mark(range, true);
                for (const auto pattern : item.patterns) {
                    const auto* operand = std::get_if<OperandPattern>(&tree.patterns[pattern.index].syntax);
                    if (!operand) continue;
                    const auto* call = std::get_if<CallExpr>(&tree.exprs[ungroup(operand->expression).index].syntax);
                    if (call && call->arguments.items.size() == 1) {
                        const auto& argument = call->arguments.items.front();
                        const auto* binding = argument.value && !argument.name && !argument.expansion
                            ? std::get_if<NameExpr>(&tree.exprs[argument.value->index].syntax) : nullptr;
                        if (binding && !binding->arguments)
                            bindInput(binding->name, {}, scrutinee, PayloadBinding{scrutinee, call->callee}, false, writable, selected.has_value());
                    }
                    // The resolver takes the payload name from the first alternative.
                    break;
                }
                arm(item.body, expected);
                if (runtimeArms) merge(merged, std::exchange(locals, before));
            }
            if (runtimeArms) locals = std::move(merged);
        }

        inline Flow arm(BodySyntax body, Expected expected, bool runtimeElseIf = false) {
            if (const auto* id = std::get_if<StmtID>(&body)) return statement(*id, runtimeElseIf);
            walk(std::get<ExprID>(body), expected, runtimeElseIf);
            return Flow::Pending;
        }
        inline bool returns(BodySyntax body) const {
            const auto* id = std::get_if<StmtID>(&body);
            if (!id) return false;
            const auto& s = tree.stmts[id->index].syntax;
            if (std::holds_alternative<ReturnStmt>(s)) return true;
            if (const auto* block = std::get_if<BlockStmt>(&s))
                return !block->hole && !block->statements.empty() && returns(block->statements.back());
            if (const auto* branch = std::get_if<IfStmt>(&s))
                return !branch->label && branch->otherwise && returns(branch->thenBranch) && returns(*branch->otherwise);
            return false;
        }
        // No checking or instantiation is allowed in a dependent arm.
        inline bool emptyInfiniteLoop(BodySyntax body) const {
            const auto* id = std::get_if<StmtID>(&body);
            if (!id) return false;
            const auto& syntax = tree.stmts[id->index].syntax;
            if (const auto* block = std::get_if<BlockStmt>(&syntax))
                return !block->hole && block->statements.size() == 1 && emptyInfiniteLoop(block->statements.front());
            const auto* loop = std::get_if<ForStmt>(&syntax);
            if (!loop || loop->head) return false;
            const auto* block = std::get_if<BlockStmt>(&tree.stmts[loop->body.index].syntax);
            return block && !block->hole && block->statements.empty();
        }

        inline Flow branches(const ConditionHead& head, BodySyntax yes, std::optional<BodySyntax> no,
                             bool runtimeElseIf, Expected expected = NoExpectedType{}) {
            const auto selected = choice(head, runtimeElseIf);
            walk(head.type);
            walk(head.condition);
            const auto range = [&](BodySyntax body) {
                return std::visit([&](auto id) {
                    if constexpr (std::is_same_v<decltype(id), StmtID>) return tree.stmts[id.index].source;
                    else return tree.exprs[id.index].source;
                }, body);
            };
            if (selected == Choice::Pending || selected == Choice::No)
                dependencies.guarded[tree.file].push_back(range(yes));
            if (no && (selected == Choice::Pending || selected == Choice::Yes))
                dependencies.guarded[tree.file].push_back(range(*no));
            if (selected == Choice::Pending) {
                auto pending = head.at.source;
                pending.end = no ? range(*no).end : range(yes).end;
                dependencies.pendingControl[tree.file].push_back(pending);
            }
            if (selectedDeclaration && !pendingPackLoop && selected != Choice::Pending) {
                const auto mark = [&](BodySyntax body, bool checked) {
                    checkedBranches.mark(range(body), checked);
                };
                mark(yes, selected != Choice::No);
                if (no) mark(*no, selected != Choice::Yes);
            }
            const bool configured = configurationConditions.contains({tree.file, head.condition.index});
            if (!configured && reachable && (selected == Choice::No || (selected == Choice::Yes && no))) {
                if (auto warning = unreachableBranch(tree, selected == Choice::No ? yes : *no, selected == Choice::Yes))
                    diagnostics.push_back(std::move(*warning));
            }
            if (selected == Choice::Yes || selected == Choice::No) {
                const auto taken = selected == Choice::Yes ? std::optional{yes} : no;
                if (!taken) return Flow::Next;
                const auto other = selected == Choice::Yes ? no : std::optional{yes};
                const auto flow = arm(*taken, expected);
                if (configured && stops(flow) && (!other || !returns(*other))) return Flow::ConfiguredStop;
                return flow;
            }
            if (selected == Choice::Pending) {
                // An unexamined arm may leave either the function or a loop.
                if (no && emptyInfiniteLoop(yes) && emptyInfiniteLoop(*no)) return Flow::Stops;
                if (reachable) {
                    mayReturn = true;
                    loopExit = Break::Outer;
                }
                // The skipped code could consume an outer binding. Do not use
                // it to prove that a later write is a second initialization.
                auto forget = [&](BodySyntax body) {
                    const auto range = std::holds_alternative<StmtID>(body)
                        ? tree.stmts[std::get<StmtID>(body).index].source : tree.exprs[std::get<ExprID>(body).index].source;
                    for (const auto& item : names.uses) {
                        if (!item.target.binding || item.range.begin < range.begin || item.range.end > range.end) continue;
                        auto it = locals.find(item.target.binding->begin);
                        if (it == locals.end() || !it->second.live) continue;
                        // A plain scalar read is a copy, even in a dependent arm.
                        if (it->second.scalar) {
                            auto uses = exposures.find({tree.file, it->first});
                            if (uses == exposures.end() || std::ranges::none_of(uses->second, [&](SourceRange at) {
                                return at.begin >= range.begin && at.end <= range.end;
                            })) continue;
                        }
                        it->second.live = false;
                    }
                };
                if (!locals.empty()) {
                    forget(yes);
                    if (no) forget(*no);
                }
                return no && returns(yes) && returns(*no) ? Flow::Stops : Flow::Pending;
            }
            auto saved = locals;
            bindInput(head.name, head.type, head.condition, &head);
            const auto left = arm(yes, expected);
            auto first = std::exchange(locals, std::move(saved));
            const auto right = no ? arm(*no, expected, true) : Flow::Next;
            if (stops(right) && !stops(left)) locals = std::move(first);
            else if (!stops(left) || stops(right)) merge(locals, first);
            if (left == Flow::Next || right == Flow::Next) return Flow::Next;
            if (stops(left) && stops(right)) return left == Flow::ConfiguredStop || right == Flow::ConfiguredStop ? Flow::ConfiguredStop : Flow::Stops;
            return left == right ? left : Flow::Pending;
        }
        inline bool noReturnCall(ExprID id) const {
            const auto* call = std::get_if<CallExpr>(&tree.exprs[ungroup(id).index].syntax);
            if (!call) return false;
            const auto* called = use(ungroup(call->callee));
            if (!called || !called->target.identity) return false;
            const auto* ref = std::get_if<DeclarationRef>(&*called->target.identity);
            if (!ref) return false;
            const auto& ast = index.files.at(ref->file)->ast;
            const auto* fn = std::get_if<FunctionDecl>(&ast.decls[ref->declaration.index].syntax);
            return fn && noReturnType(ast, fn->result);
        }
        inline bool noReturnType(const AST& ast, TypeID type) const {
            const auto* builtin = std::get_if<BuiltinType>(&ast.types[type.index].syntax);
            return builtin && interner.text(builtin->spelling) == "^";
        }
        inline Flow statement(StmtID id, bool runtimeElseIf = false) {
            const auto& s = tree.stmts[id.index].syntax;
            if (const auto* block = std::get_if<BlockStmt>(&s)) {
                const auto entry = reachable;
                auto flow = Flow::Next;
                for (auto child : block->statements) {
                    if (reachable && stops(flow) && !block->hole) {
                        auto range = tree.stmts[child.index].source;
                        range.end = tree.stmts[block->statements.back().index].source.end;
                        if (range.end > range.begin) {
                            if (flow == Flow::ConfiguredStop) configurationUnreachable.push_back(range);
                            else diagnostics.push_back({"flow.unreachable", "Unreachable code.", range, {}, DiagnosticSeverity::Warning});
                        }
                        reachable = false;
                    }
                    const auto next = statement(child);
                    if (!stops(flow) && next != Flow::Next) flow = next;
                }
                reachable = entry;
                return block->hole ? Flow::Pending : flow;
            }
            if (const auto* branch = std::get_if<IfStmt>(&s))
                return branches(branch->head, branch->thenBranch, branch->otherwise, runtimeElseIf);
            if (const auto* loop = std::get_if<ForStmt>(&s)) {
                auto before = locals;
                const auto* iterator = loop->head ? std::get_if<IteratorFor>(&*loop->head) : nullptr;
                const auto* head = loop->head ? std::get_if<CStyleFor>(&*loop->head) : nullptr;
                const auto iterations = iterator ? iteratorIterations(*iterator) : PackIterations{};
                if (head) { walk(head->initializer); walk(head->condition); }
                else if (!iterator) walk(loop->head);
                if (iterations.unrolled && !iterations.count) {
                    const auto at = tree.stmts[loop->body.index].source;
                    dependencies.packBodies[tree.file].push_back(at);
                    if (!pack(use(ungroup(iterator->iterable)))) dependencies.guarded[tree.file].push_back(at);
                }
                if (iterations.unrolled && !iterations.count) dependencies.pendingControl[tree.file].push_back(tree.stmts[id.index].source);
                if (iterations.count == 0) return Flow::Next;
                const auto pending = std::exchange(pendingPackLoop, pendingPackLoop || (iterations.unrolled && !iterations.count));
                const auto* conditionHead = loop->head ? std::get_if<ConditionHead>(&*loop->head) : nullptr;
                if ((head && pendingCondition(head->condition))
                    || (conditionHead && !conditionHead->type && pendingCondition(conditionHead->condition)))
                    dependencies.pendingControl[tree.file].push_back(tree.stmts[id.index].source);
                if (iterator) {
                    bindInput(iterator->name, iterator->type, iterator->iterable, IteratorBinding{id, iterator}, iterations.unrolled);
                    if (iterator->name && iterations.unrolled
                        && (dependentPackOperand(iterator->iterable) || iterations.dependentElement))
                        locals.at(iterator->name->at.source.begin).dependentPackElement = true;
                }
                if (conditionHead) bindInput(conditionHead->name, conditionHead->type, conditionHead->condition, conditionHead);
                const auto condition = !loop->head ? std::optional{true}
                    : head ? knownBool(head->condition)
                    : conditionHead && !conditionHead->type ? knownBool(conditionHead->condition)
                    : std::nullopt;
                const bool entry = reachable;
                if (entry && condition == false) {
                    if (auto warning = unreachableBranch(tree, loop->body, false)) diagnostics.push_back(std::move(*warning));
                    reachable = false;
                }
                const auto outerBreak = std::exchange(loopExit, Break::None);
                statement(loop->body);
                if (head && head->step) {
                    const auto saved = std::exchange(loopPost, tree.exprs[head->step->index].source);
                    walk(*head->step);
                    loopPost = saved;
                }
                pendingPackLoop = pending;
                reachable = entry;
                const bool forever = condition == true && loopExit == Break::None;
                if (loopExit != Break::Outer) loopExit = outerBreak;
                merge(locals, before);
                if (forever) return Flow::Stops;
                return Flow::Pending;
            }
            if (const auto* decl = std::get_if<DestructuringStmt>(&s)) {
                walk(decl->initializer);
                for (const auto& item : decl->bindings)
                    if (const auto* name = decl->names(item).first)
                        bindInput(*name, {}, decl->initializer, decl, false, decl->mutableBindings);
                return Flow::Pending;
            }
            if (const auto* ret = std::get_if<ReturnStmt>(&s)) {
                if (reachable && (!ret->value || !noReturnCall(*ret->value))) mayReturn = true;
                if (ret->value) walk(*ret->value, expectedType(returnType));
                return Flow::Stops;
            }
            if (const auto* body = std::get_if<ExpressionBodyStmt>(&s)) {
                if (reachable && !noReturnCall(body->expression)) mayReturn = true;
                walk(body->expression, expectedType(returnType));
                return Flow::Stops;
            }
            if (const auto* expr = std::get_if<ExpressionStmt>(&s)) {
                walk(expr->expression);
                return noReturnCall(expr->expression) ? Flow::Stops : Flow::Pending;
            }
            if (const auto* stmt = std::get_if<ExpansionStmt>(&s)) {
                const auto at = tree.stmts[id.index].source;
                const auto pattern = ungroup(stmt->pattern);
                const auto* name = use(pattern);
                if (checkDefinition(at) && pack(name) && name->expansion && name->expansion->begin == at.begin)
                    diagnostics.push_back({"type.discarded-place", "A place by itself has no effect here.",
                        tree.exprs[stmt->pattern.index].source, {}, DiagnosticSeverity::Error, {},
                        "Write `...(~args);` to destroy the pack elements."});
                walk(stmt->pattern);
                if (reachable && checkDefinition(at)) {
                    const auto* op = std::get_if<PrefixExpr>(&tree.exprs[pattern.index].syntax);
                    if (op && interner.text(op->operation) == "~") {
                        const auto* selected = use(ungroup(op->operand));
                        if (pack(selected) && selected->expansion && selected->expansion->begin == at.begin)
                            if (auto* binding = local(op->operand)) binding->packVoided = true;
                    }
                }
                return Flow::Pending;
            }
            if (const auto* exit = std::get_if<BreakStmt>(&s)) {
                if (reachable) noteBreak(exit->label.has_value());
                if (exit->value) walk(*exit->value, PendingExpectedType{});
                return Flow::Stops;
            }
            walk(s);
            if (const auto* decl = std::get_if<DeclarationStmt>(&s)) {
                const auto* vars = std::get_if<VariableDecl>(&tree.decls[decl->declaration.index].syntax);
                if (vars && std::ranges::all_of(vars->declarators, [&](const Declarator& item) {
                    return std::holds_alternative<LiteralExpr>(tree.exprs[ungroup(item.initializer).index].syntax)
                        || knownBool(item.initializer).has_value();
                })) return Flow::Next;
            }
            if (std::holds_alternative<ContinueStmt>(s)) return Flow::Stops;
            return Flow::Pending;
        }
        inline void parameters(const Parameters& params) {
            for (const auto& p : params.items)
                if (p.type && !p.receiver) bind(p.name, *p.type, {}, RuntimePresence::Always);
        }
        inline bool disabled(const std::optional<DeclarationCondition>& guard) const {
            return guard && conditionChoice(guard->expression) == Choice::No;
        }

        inline void checkConditionNames(const std::optional<DeclarationCondition>& guard) {
            if (!guard) return;
            const auto first = diagnostics.size();
            const auto firstWrite = writes.size();
            auto saved = locals;
            const auto previousReachable = reachable;
            const auto previousReturn = mayReturn;
            const auto previousExit = loopExit;
            walk(guard->expression);
            locals = std::move(saved);
            reachable = previousReachable;
            mayReturn = previousReturn;
            loopExit = previousExit;
            writes.resize(firstWrite);
            // Only name availability is checked in this pass. The condition evaluator owns flow diagnostics.
            diagnostics.erase(std::remove_if(diagnostics.begin() + first, diagnostics.end(), [](const Diagnostic& issue) {
                return issue.code != "type.unknown-name" && issue.code != "type.compiler-item";
            }), diagnostics.end());
        }
        inline void members(const std::vector<DeclID>& declarations, bool generic, const std::optional<DeclarationCondition>& guard) {
            const auto selected = guard ? conditionChoice(guard->expression) : Choice::Yes;
            if (selected == Choice::No) return;
            const auto previous = std::exchange(selectedDeclaration, selectedDeclaration && selected == Choice::Yes);
            for (auto member : declarations) declaration(member, generic);
            selectedDeclaration = previous;
        }
        template<typename Fn>
        inline void callable(DeclID declaration, const Fn& fn, bool generic) {
            checkConditionNames(fn.condition);
            const auto selected = fn.condition ? conditionChoice(fn.condition->expression) : Choice::Yes;
            if (selected == Choice::No) return;
            const bool runtimePack = std::ranges::any_of(fn.parameters.items, &Parameter::pack);
            comptimeParameters(fn.comptimeParameters);
            checkRuntimePacks(fn.parameters);
            if (!fn.body || (!generic && !fn.comptimeParameters && !runtimePack)) return;
            locals.clear();
            returnType = fn.result;
            mayReturn = false;
            loopExit = Break::None;
            const auto before = diagnostics.size();
            const auto previousSelection = std::exchange(selectedDeclaration, selectedDeclaration && selected == Choice::Yes);
            if (selectedDeclaration) dependencies.bodies.emplace(tree.file, declaration.index);
            parameters(fn.parameters);
            const auto flow = statement(*fn.body);
            selectedDeclaration = previousSelection;
            const std::optional<TypeID> result = fn.result;
            if constexpr (std::is_same_v<Fn, FunctionDecl>) {
                if (stops(flow) && !mayReturn && loopExit == Break::None && fn.name && !noReturnType(tree, fn.result)
                    && !std::holds_alternative<IteratorType>(tree.types[fn.result.index].syntax)
                    && !index.files.at(tree.file)->hasError(tree.stmts[fn.body->index].source)
                    && std::none_of(diagnostics.begin() + before, diagnostics.end(),
                        [](const Diagnostic& d) { return d.severity == DiagnosticSeverity::Error; }))
                    diagnostics.push_back(neverReturnsWarning(tree.types[fn.result.index].source));
            }
            if (flow != Flow::Next || !result) return;
            // A pending branch or call may still prevent fallthrough. Only
            // diagnose a proven path with a concrete, non-void result.
            const auto& refs = names.types[result->index];
            if (refs.empty() || names.uses[refs.back()].target.status != NameStatus::Builtin
                || !std::holds_alternative<NamedType>(tree.types[result->index].syntax)) return;
            auto at = tree.stmts[fn.body->index].source;
            if (at.end > at.begin) at.begin = at.end - 1;
            diagnostics.push_back({"type.return-path", "The end of this function is reachable without a return value.", at});
        }
        inline void declaration(DeclID id, bool generic) {
            const auto& s = tree.decls[id.index].syntax;
            if (const auto* e = std::get_if<ExportDecl>(&s)) declaration(e->declaration, generic);
            else if (const auto* v = std::get_if<TopLevelVisibilityDecl>(&s)) declaration(v->declaration, generic);
            else if (const auto* m = std::get_if<MemberDecl>(&s)) declaration(m->declaration, generic);
            else if (const auto* fn = std::get_if<FunctionDecl>(&s)) callable(id, *fn, generic);
            else if (const auto* op = std::get_if<OperatorDecl>(&s)) callable(id, *op, generic);
            else if (const auto* vars = std::get_if<VariableDecl>(&s)) {
                for (const auto& item : vars->declarators) if (item.comptimeParameters) {
                    locals.clear();
                    comptimeParameters(item.comptimeParameters);
                    walk(item.initializer, expectedType(vars->type));
                }
            }
            else if (const auto* alias = std::get_if<AliasDecl>(&s); alias && alias->parameters) {
                comptimeParameters(alias->parameters);
                walk(alias->target);
            }
            else if (const auto* d = std::get_if<DestructorDecl>(&s); d && generic) {
                locals.clear();
                returnType.reset();
                statement(d->body);
            } else if (const auto* t = std::get_if<TypeDecl>(&s)) {
                checkConditionNames(t->condition);
                if (disabled(t->condition)) return;
                comptimeParameters(t->parameters);
                members(t->body.members, generic || t->parameters.has_value(), t->condition);
            } else if (const auto* e = std::get_if<EnumDecl>(&s)) {
                checkConditionNames(e->condition);
                if (disabled(e->condition)) return;
                comptimeParameters(e->parameters);
                members(e->body.members, generic || e->parameters.has_value(), e->condition);
            } else if (const auto* t = std::get_if<TraitDecl>(&s)) {
                comptimeParameters(t->parameters);
                for (auto member : t->body.members) declaration(member, true);
            } else if (const auto* dup = std::get_if<DupDecl>(&s)) {
                checkConditionNames(dup->condition);
            } else if (const auto* impl = std::get_if<TraitImplementationDecl>(&s)) {
                checkConditionNames(impl->condition);
                const auto definition = implementationDefinitions.find({tree.file, id.index});
                if (definition != implementationDefinitions.end()) {
                    const auto previous = std::exchange(selectedDeclaration, true);
                    for (auto member : definition->second) declaration(member, true);
                    selectedDeclaration = previous;
                } else if (!disabled(impl->condition)) members(impl->body.members, generic, impl->condition);
            }
        }
    public:
        inline GenericBodyChecks(const NameIndex& index, const AST& tree, const std::map<FileID, FileNames>& names, const Interner& interner,
                                 const Exposures& exposures, const ImplementationDefinitions& implementationDefinitions,
                                 const std::set<std::size_t>& variants, const EvaluateCondition& evaluateCondition, const EvaluateMatch& evaluateMatch,
                                 const RuntimeInput& runtimeInput, const RuntimeOperation& runtimeOperation, const ParameterDependency& parameterDependency,
                                 const TypePack& typePack, const ArgumentTypes& argumentTypes, const EquivalentTypes& equivalentTypes,
                                 const DuplicatesImplicitly& duplicatesImplicitly, const IndependentOperand& independentOperand,
                                 const CompilerCondition& compilerCondition,
                                 const InspectReflection& inspectReflection, const BindLocal& bindLocal,
                                 const CountPackIterations& countPackIterations, std::vector<Diagnostic>& diagnostics,
                                 std::vector<Diagnostic>& writes, FileBranches& checkedBranches, DefinitionDependencies& dependencies,
                                 const std::set<std::pair<FileID, std::size_t>>& configurationConditions, std::vector<SourceRange>& configurationUnreachable)
            : index(index), tree(tree), allNames(names), names(names.at(tree.file)), interner(interner), exposures(exposures),
              implementationDefinitions(implementationDefinitions), variants(variants),
              evaluateCondition(evaluateCondition), evaluateMatch(evaluateMatch), runtimeInput(runtimeInput), runtimeOperation(runtimeOperation), parameterDependency(parameterDependency), typePack(typePack),
              argumentTypes(argumentTypes), equivalentTypes(equivalentTypes),
              duplicatesImplicitly(duplicatesImplicitly), independentOperand(independentOperand), compilerCondition(compilerCondition), inspectReflection(inspectReflection),
              bindLocal(bindLocal), countPackIterations(countPackIterations),
              dependencies(dependencies),
              checkedBranches(checkedBranches), configurationConditions(configurationConditions), configurationUnreachable(configurationUnreachable),
              diagnostics(diagnostics), writes(writes) {
            for (const auto& use : this->names.uses) {
                if (use.expansion) expansionRanges.push_back(*use.expansion);
                if ((use.target.binding && use.target.binding->file == tree.file) || use.target.kind == "type-dependent") localUses.push_back(&use);
            }
            std::ranges::sort(localUses, {}, [](const NameUse* use) { return use->range.begin; });
            std::ranges::sort(expansionRanges, [](SourceRange a, SourceRange b) {
                return a.begin < b.begin || (a.begin == b.begin && a.end > b.end);
            });
            expansionRanges.erase(std::unique(expansionRanges.begin(), expansionRanges.end()), expansionRanges.end());
        }

        static inline void check(const NameIndex& index, const std::map<FileID, FileNames>& names,
                                 const Interner& interner, const Exposures& exposures,
                                 const ImplementationDefinitions& implementationDefinitions, const EvaluateCondition& evaluateCondition, const EvaluateMatch& evaluateMatch,
                                 const RuntimeInput& runtimeInput, const RuntimeOperation& runtimeOperation, const ParameterDependency& parameterDependency,
                                 const ArgumentTypes& argumentTypes, const EquivalentTypes& equivalentTypes,
                                 const DuplicatesImplicitly& duplicatesImplicitly, const IndependentOperand& independentOperand,
                                 const CompilerCondition& compilerCondition,
                                 const InspectReflection& inspectReflection, const BindLocal& bindLocal,
                                 const CountPackIterations& countPackIterations, const TypePack& typePack,
                                 ProgramTypes& result, DefinitionDependencies& dependencies,
                                 const std::set<std::pair<FileID, std::size_t>>& configurationConditions, llvm::function_ref<void()> checkpoint = {}) {
            std::set<std::size_t> variants;
            for (const auto& [key, members] : index.members)
                if (members.enumeration) for (const auto& [name, target] : members.names)
                    if (target.kind == "variant") variants.insert(name.index);
            std::vector<Diagnostic> definitions;
            for (const auto& [file, input] : index.files) {
                if (checkpoint) checkpoint();
                GenericBodyChecks checker(index, input->ast, names, interner, exposures, implementationDefinitions, variants, evaluateCondition, evaluateMatch,
                    runtimeInput, runtimeOperation, parameterDependency, typePack, argumentTypes,
                    equivalentTypes, duplicatesImplicitly, independentOperand, compilerCondition, inspectReflection, bindLocal, countPackIterations,
                    definitions, result.definitionWrites, result.checkedBranches[file], dependencies, configurationConditions, result.configurationUnreachable[file]);
                std::size_t count = 0;
                for (auto decl : input->ast.declarations) {
                    if (checkpoint && count++ % 64 == 0) checkpoint();
                    checker.declaration(decl, false);
                }
            }
            std::erase_if(definitions, [&](const Diagnostic& issue) {
                return issue.originalRange && compilerErrorIn(result.diagnostics, issue.range);
            });
            publish(definitions, result.diagnostics);
        }

        // Only diagnostics proved at the definition supersede specializations.
        // Other diagnostics retain their individual arguments and call sites.
        static inline void publish(const std::vector<Diagnostic>& definitions, std::vector<Diagnostic>& output) {
            if (definitions.empty()) return;
            std::set<std::pair<SourceRange, std::string_view>> sites;
            for (const auto& d : definitions) {
                const auto at = d.originalRange.value_or(d.range);
                sites.emplace(at, d.code);
                if (d.code == "type.compiler-condition") sites.emplace(at, "type.condition");
            }
            std::erase_if(output, [&](const Diagnostic& d) {
                return sites.contains({d.originalRange.value_or(d.range), d.code}) || (d.code == "type.instantiation" && std::ranges::any_of(d.related, [&](const auto& note) {
                    const auto* at = std::get_if<SourceRange>(&note.location);
                    return at && note.message == "Required operator" && sites.contains({*at, "type.binary-operator"});
                }));
            });
            output.insert(output.end(), definitions.begin(), definitions.end());
        }

        static inline void publishIndependent(std::vector<Diagnostic> definitions, std::vector<Diagnostic>& output) {
            std::set<std::tuple<SourceRange, std::string, std::string>> sites;
            const auto key = [](const Diagnostic& item) { return std::tuple{item.range, item.code, item.message}; };
            std::set<SourceRange> operators;
            for (const auto& item : definitions) if (item.code == "type.binary-operator") operators.insert(item.range);
            std::erase_if(definitions, [&](const Diagnostic& item) { return !sites.insert(key(item)).second; });
            if (definitions.empty()) return;
            std::erase_if(output, [&](const Diagnostic& item) {
                return sites.contains(key(item)) || (item.code == "type.instantiation" && std::ranges::any_of(item.related, [&](const auto& note) {
                    const auto* at = std::get_if<SourceRange>(&note.location);
                    return at && note.message == "Required operator" && operators.contains(*at);
                }));
            });
            output.append_range(std::move(definitions));
        }
    };
} // namespace AOO::Frontend