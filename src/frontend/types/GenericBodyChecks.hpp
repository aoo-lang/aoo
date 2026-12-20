#pragma once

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

#include "resolve/NameIndex.hpp"
#include "semanticTypes.hpp"

namespace AOO::Frontend {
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
        using ArgumentTypes = std::function<std::vector<std::optional<WrittenType>>(FileID, ExprID, const Arguments&)>;
        using EquivalentTypes = std::function<bool(FileID, TypeID, TypeID)>;
        using DuplicatesImplicitly = std::function<std::optional<bool>(FileID, TypeID)>;
        using UnboundOperands = std::function<std::vector<Diagnostic>(FileID, ExprID)>;
        using InspectReflection = std::function<std::vector<Diagnostic>(FileID, TypeOrExpr, const std::vector<SourceRange>&)>;
        using BindReflection = std::function<void(FileID, const SpelledName&, TypeID, std::optional<ExprID>)>;
        struct PackIterations { bool unrolled = false; std::optional<std::size_t> count{}; };
        using CountPackIterations = std::function<PackIterations(FileID, ExprID)>;

    private:
        struct NoExpectedType {};
        struct PendingExpectedType {};
        using Expected = std::variant<NoExpectedType, PendingExpectedType, WrittenType>;
        using EvaluateCondition = std::function<std::optional<bool>(FileID, ExprID)>;
        const NameIndex& index;
        const AST& tree;
        const std::map<FileID, FileNames>& allNames;
        const FileNames& names;
        const Interner& interner;
        using Exposures = std::map<std::pair<FileID, std::size_t>, std::vector<SourceRange>>;
        const Exposures& exposures;
        const std::set<std::size_t>& variants;
        const EvaluateCondition& evaluateCondition;
        const ArgumentTypes& argumentTypes;
        const EquivalentTypes& equivalentTypes;
        const DuplicatesImplicitly& duplicatesImplicitly;
        const UnboundOperands& unboundOperands;
        const InspectReflection& inspectReflection;
        const BindReflection& bindReflection;
        const CountPackIterations& countPackIterations;
        std::vector<SourceRange> expansionRanges;
        bool selectedDeclaration = true;
        bool pendingPackLoop = false;
        std::optional<TypeID> returnType;
        std::vector<Diagnostic>& diagnostics;
        std::vector<Diagnostic>& writes;

        enum class Flow { Next, Stops, Pending };
        enum class Choice { Yes, No, Both, Pending };
        struct Binding {
            std::optional<bool> immutable;
            bool live;
            bool scalar;
            bool runtime;
            TypeID type;
            std::optional<bool> constant{};
        };
        using Locals = std::map<std::size_t, Binding>;
        Locals locals;
        bool reachable = true;
        bool mayReturn = false;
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
        std::set<std::size_t> unconstrainedTypes;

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
            if (!pack(name) || name->expansion) walk(base);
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
                const auto kind = param.category ? interner.text(*param.category) : "value";
                if (kind == "type") unconstrainedTypes.insert(site);
                if (param.pack) packs.emplace(site, Pack{kind});
            }
        }
        inline bool sameElementType(TypeID a, TypeID b) const {
            const auto* left = directName(a);
            const auto* right = directName(b);
            if (std::ranges::any_of(std::array{left, right}, [&](auto name) {
                return name && name->target.binding && unconstrainedTypes.contains(name->target.binding->begin);
            })) return true;
            if (left && right) {
                if (left->target.identity && left->target.identity == right->target.identity) return true;
                if (left->target.binding && left->target.binding == right->target.binding) return true;
                if (left->target.status == NameStatus::Builtin && right->target.status == NameStatus::Builtin && left->name == right->name) return true;
            }
            return equivalentTypes(tree.file, a, b);
        }
        inline void checkRuntimePacks(const Parameters& params) {
            std::optional<TypeID> previous;
            for (const auto& param : params.items) {
                if (!param.type || !param.pack) {
                    if (param.type) if (const auto* name = directName(elementType(*param.type)); pack(name)) checkPackUse(name);
                    previous.reset();
                    continue;
                }
                bool writable = false;
                const auto element = elementType(*param.type, &writable);
                const auto* name = directName(element);
                if (param.name) packs.emplace(param.name->at.source.begin, Pack{"value", true, writable, pack(name) ? name->target.binding : std::nullopt, param.type});
                if (const auto* source = pack(name); source && source->kind != "type" && source->kind != "enum")
                    diagnostics.push_back({"type.pack-kind", "A runtime parameter needs a pack of types as its element type.", name->range});
                if (previous && sameElementType(*previous, element))
                    diagnostics.push_back({"type.pack-adjacent", "Adjacent runtime packs cannot accept the same element type.", param.at.source});
                previous = element;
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
        inline Expected expectedType(std::optional<TypeID> id) const {
            return id ? Expected{WrittenType{tree.file, *id}} : Expected{NoExpectedType{}};
        }

        inline bool couldBeVariant(Symbol name, WrittenType written) const {
            const auto [file, id] = written;
            const auto& fileNames = allNames.at(file);
            const auto& syntax = index.files.at(file)->ast.types[id.index].syntax;
            if (const auto* group = std::get_if<GroupType>(&syntax)) return couldBeVariant(name, {file, group->type});
            if (const auto* q = std::get_if<QualifierType>(&syntax)) {
                const auto* base = std::get_if<TypeID>(&q->type);
                return interner.text(q->qualifier) == "!" && (!base || couldBeVariant(name, {file, *base}));
            }
            if (std::holds_alternative<BuiltinType>(syntax)) return false;
            if (std::holds_alternative<NamedType>(syntax) || std::holds_alternative<PathType>(syntax)) {
                const auto& refs = fileNames.types[id.index];
                if (refs.empty()) return true;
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
                return true;
            }
            return std::holds_alternative<TypeOf>(syntax) || std::holds_alternative<ErrorType>(syntax);
        }

        inline void unknown(const NameUse* name, Expected expected = NoExpectedType{}) {
            if (!name || !name->name || name->target.status != NameStatus::None) return;
            // Only the expected enum can supply an unqualified constructor.
            // With a dependent context, lack of any candidate is still conclusive.
            if (!std::holds_alternative<NoExpectedType>(expected) && variants.contains(name->name->index)) {
                const auto* written = std::get_if<WrittenType>(&expected);
                if (!written || couldBeVariant(*name->name, *written)) return;
            }
            diagnostics.push_back({"type.unknown-name",
                "No binding for " + diagnosticCode(interner.text(*name->name)) + " in this context.", name->range});
        }
        inline std::optional<bool> knownBool(ExprID id) const {
            id = ungroup(id);
            const auto& s = tree.exprs[id.index].syntax;
            if (const auto* op = std::get_if<PrefixExpr>(&s); op && interner.text(op->operation) == "!") {
                if (const auto value = knownBool(op->operand)) return !*value;
                return {};
            }
            const auto* name = use(id);
            if (name && name->target.binding && std::holds_alternative<NameExpr>(s)) {
                const auto it = locals.find(name->target.binding->begin);
                if (it != locals.end() && (!it->second.live || it->second.constant))
                    return it->second.live ? it->second.constant : std::nullopt;
            }
            return evaluateCondition(tree.file, id);
        }
        inline bool runtime(ExprID id) {
            id = ungroup(id);
            const auto& s = tree.exprs[id.index].syntax;
            if (std::holds_alternative<NameExpr>(s)) {
                const auto* name = use(id);
                if (name && (name->target.kind == "parameter" || name->target.kind == "receiver")) return true;
                const auto* binding = local(id);
                return binding && (binding->runtime || binding->immutable == false);
            }
            if (const auto* op = std::get_if<BinaryExpr>(&s)) return runtime(op->left) || runtime(op->right);
            if (const auto* op = std::get_if<ComparisonExpr>(&s)) {
                const auto test = [&](TypeOrExpr side) {
                    const auto* e = std::get_if<ExprID>(&side);
                    return e && runtime(*e);
                };
                return test(op->left) || test(op->right);
            }
            if (const auto* op = std::get_if<PrefixExpr>(&s)) return runtime(op->operand);
            if (const auto* call = std::get_if<CallExpr>(&s)) {
                const auto* callee = use(call->callee);
                return callee && (callee->target.kind == "FunctionDecl" || callee->target.kind == "member");
            }
            return false;
        }
        inline Choice choice(const ConditionHead& head, bool runtimeElseIf) {
            if (!canSelectCompileTimeBranch(head, runtimeElseIf) || runtime(head.condition)) return Choice::Both;
            if (const auto value = knownBool(head.condition)) return *value ? Choice::Yes : Choice::No;
            return Choice::Pending;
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

        inline void bind(const std::optional<SpelledName>& name, TypeID id, std::optional<ExprID> initializer = {}) {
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
            const auto value = !writable && initializer ? knownBool(*initializer) : std::nullopt;
            locals[name->at.source.begin] = {immutable, true, scalar, initializer && runtime(*initializer), id, value};
            if (selectedDeclaration && !pendingPackLoop) bindReflection(tree.file, *name, id, initializer);
        }
        inline void write(ExprID operand, SourceRange at) {
            auto* b = local(operand);
            if (!b) return; // Projections such as *p require the substituted type.
            if (b->immutable == true && b->live) {
                const auto* name = use(ungroup(operand));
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
        inline void walk(TypeID id) {
            const auto& s = tree.types[id.index].syntax;
            if (std::holds_alternative<NamedType>(s)) {
                unknown(use(id));
                checkPackUse(use(id));
            }
            if (const auto* path = std::get_if<PathType>(&s)) return checkPath(id, path->segment, path->base);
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
            if (const auto* expr = std::get_if<ExprID>(&*arg.value)) walk(*expr, PendingExpectedType{});
            else walk(std::get<TypeID>(*arg.value));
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
        inline void walk(const UnwrapHandler& handler) {
            if (reachable && handler.action) {
                mayReturn |= interner.text(*handler.action) == "return";
                if (interner.text(*handler.action) == "break") noteBreak(handler.label.has_value());
            }
            if (handler.value) walk(*handler.value, PendingExpectedType{});
            if (handler.match) matchArms(*handler.match, PendingExpectedType{});
            walk(handler.block);
        }

        inline void walk(ExprID id, Expected expected = NoExpectedType{}, bool runtimeElseIf = false) {
            const auto& node = tree.exprs[id.index];
            const auto& s = node.syntax;
            diagnostics.append_range(unboundOperands(tree.file, id));
            if (const auto* group = std::get_if<GroupExpr>(&s)) {
                walk(group->expression, expected);
            } else if (const auto* name = std::get_if<NameExpr>(&s)) {
                unknown(use(id), expected);
                checkPackUse(use(id));
                walk(name->arguments);
                // Reading an aggregate can transfer ownership. Do not assume
                // it is still live until the concrete ownership pass has run.
                if (auto* b = local(id); b && !b->scalar) b->live = false;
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
                    auto rhs = Expected{NoExpectedType{}};
                    if (op == "=" || op == ":=") rhs = lhs ? expectedType(lhs->type) : Expected{PendingExpectedType{}};
                    walk(a->right, rhs);
                    write(a->left, node.source);
                }
            } else if (const auto* compare = std::get_if<ComparisonExpr>(&s)) {
                const auto operand = [&](const TypeOrExpr& value) {
                    if (const auto* expression = std::get_if<ExprID>(&value)) walk(*expression, PendingExpectedType{});
                    else walk(value);
                };
                operand(compare->left);
                operand(compare->right);
            } else if (const auto* prefix = std::get_if<PrefixExpr>(&s)) {
                const auto op = interner.text(prefix->operation);
                walk(prefix->operand, op == "dup" ? expected : Expected{NoExpectedType{}});
                if (op == "~") if (auto* b = local(prefix->operand)) b->live = false;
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
                const bool bare = std::holds_alternative<NameExpr>(tree.exprs[callee.index].syntax);
                walk(call->callee, bare ? expected : Expected{NoExpectedType{}});
                const auto types = argumentTypes(tree.file, callee, call->arguments);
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
                    walk(*arg.value, expectation);
                }
            } else if (const auto* subscript = std::get_if<IndexExpr>(&s)) {
                reflection(id, subscript->operand);
                const auto* name = directName(subscript->operand);
                if (pack(name) && !name->expansion) {
                    if (subscript->slice)
                        diagnostics.push_back({"type.pack-index", "A parameter pack cannot be sliced.", node.source});
                    else checkIndex(*name, subscript->index);
                } else walk(subscript->operand);
                walk(subscript->index);
            } else if (const auto* path = std::get_if<PathExpr>(&s)) checkPath(id, path->segment, path->base);
            else if (const auto* match = std::get_if<MatchExpr>(&s)) {
                walk(match->scrutinee);
                matchArms(match->body, expected);
            } else if (const auto* branch = std::get_if<IfExpr>(&s)) {
                branches(branch->head, branch->thenBranch, branch->otherwise, runtimeElseIf, expected);
            } else if (const auto* lambda = std::get_if<LambdaExpr>(&s)) {
                walk(lambda->captures);
                auto saved = locals;
                const auto outer = std::exchange(reachable, true);
                const auto outerReturn = std::exchange(mayReturn, false);
                const auto outerBreak = std::exchange(loopExit, Break::None);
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

        inline void matchArms(const MatchBody& match, Expected expected) {
            for (const auto& item : match.arms) {
                walk(item.patterns);
                arm(item.body, expected);
            }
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
            if (reachable && (selected == Choice::No || (selected == Choice::Yes && no))) {
                if (auto warning = unreachableBranch(tree, selected == Choice::No ? yes : *no, selected == Choice::Yes))
                    diagnostics.push_back(std::move(*warning));
            }
            if (selected == Choice::Yes) return arm(yes, expected);
            if (selected == Choice::No) return no ? arm(*no, expected) : Flow::Next;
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
            const auto left = arm(yes, expected);
            auto first = std::exchange(locals, std::move(saved));
            const auto right = no ? arm(*no, expected, true) : Flow::Next;
            if (right == Flow::Stops && left != Flow::Stops) locals = std::move(first);
            else if (left != Flow::Stops || right == Flow::Stops) merge(locals, first);
            if (left == Flow::Next || right == Flow::Next) return Flow::Next;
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
                    if (reachable && flow == Flow::Stops && !block->hole) {
                        auto range = tree.stmts[child.index].source;
                        range.end = tree.stmts[block->statements.back().index].source.end;
                        if (range.end > range.begin)
                            diagnostics.push_back({"flow.unreachable", "Unreachable code.", range, {}, DiagnosticSeverity::Warning});
                        reachable = false;
                    }
                    const auto next = statement(child);
                    if (flow != Flow::Stops && next != Flow::Next) flow = next;
                }
                reachable = entry;
                return block->hole ? Flow::Pending : flow;
            }
            if (const auto* branch = std::get_if<IfStmt>(&s))
                return branches(branch->head, branch->thenBranch, branch->otherwise, runtimeElseIf);
            if (const auto* loop = std::get_if<ForStmt>(&s)) {
                auto before = locals;
                const auto* iterator = loop->head ? std::get_if<IteratorFor>(&*loop->head) : nullptr;
                const auto iterations = iterator ? iteratorIterations(*iterator) : PackIterations{};
                if (!iterator) walk(loop->head);
                if (iterations.count == 0) return Flow::Next;
                const auto pending = std::exchange(pendingPackLoop, pendingPackLoop || (iterations.unrolled && !iterations.count));
                const auto* head = loop->head ? std::get_if<CStyleFor>(&*loop->head) : nullptr;
                const auto* conditionHead = loop->head ? std::get_if<ConditionHead>(&*loop->head) : nullptr;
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
                pendingPackLoop = pending;
                reachable = entry;
                const bool forever = condition == true && loopExit == Break::None;
                if (loopExit != Break::Outer) loopExit = outerBreak;
                merge(locals, before);
                if (forever) return Flow::Stops;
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
                if (p.type && !p.receiver) bind(p.name, *p.type);
        }
        inline bool disabled(const std::optional<DeclarationCondition>& guard) const {
            return guard && evaluateCondition(tree.file, guard->expression) == false;
        }
        inline void members(const std::vector<DeclID>& declarations, bool generic, const std::optional<DeclarationCondition>& guard) {
            const auto previous = std::exchange(selectedDeclaration, selectedDeclaration
                && (!guard || evaluateCondition(tree.file, guard->expression) == true));
            for (auto member : declarations) declaration(member, generic);
            selectedDeclaration = previous;
        }
        template<typename Fn>
        inline void callable(const Fn& fn, bool generic) {
            if (disabled(fn.condition)) return;
            const bool runtimePack = std::ranges::any_of(fn.parameters.items, &Parameter::pack);
            comptimeParameters(fn.comptimeParameters);
            checkRuntimePacks(fn.parameters);
            if (!fn.body || (!generic && !fn.comptimeParameters && !runtimePack)) return;
            locals.clear();
            returnType = fn.result;
            mayReturn = false;
            loopExit = Break::None;
            const auto before = diagnostics.size();
            const auto previousSelection = std::exchange(selectedDeclaration, selectedDeclaration
                && (!fn.condition || evaluateCondition(tree.file, fn.condition->expression) == true));
            parameters(fn.parameters);
            const auto flow = statement(*fn.body);
            selectedDeclaration = previousSelection;
            const std::optional<TypeID> result = fn.result;
            if constexpr (std::is_same_v<Fn, FunctionDecl>) {
                if (flow == Flow::Stops && !mayReturn && loopExit == Break::None && fn.name && !noReturnType(tree, fn.result)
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
            else if (const auto* fn = std::get_if<FunctionDecl>(&s)) callable(*fn, generic);
            else if (const auto* op = std::get_if<OperatorDecl>(&s)) callable(*op, generic);
            else if (const auto* alias = std::get_if<AliasDecl>(&s); alias && alias->parameters) {
                comptimeParameters(alias->parameters);
                walk(alias->target);
            }
            else if (const auto* d = std::get_if<DestructorDecl>(&s); d && generic) {
                locals.clear();
                returnType.reset();
                statement(d->body);
            } else if (const auto* t = std::get_if<TypeDecl>(&s); t && !disabled(t->condition)) {
                comptimeParameters(t->parameters);
                members(t->body.members, generic || t->parameters.has_value(), t->condition);
            } else if (const auto* e = std::get_if<EnumDecl>(&s); e && !disabled(e->condition)) {
                comptimeParameters(e->parameters);
                members(e->body.members, generic || e->parameters.has_value(), e->condition);
            } else if (const auto* t = std::get_if<TraitDecl>(&s)) {
                comptimeParameters(t->parameters);
                for (auto member : t->body.members) declaration(member, generic || t->parameters.has_value());
            } else if (const auto* impl = std::get_if<TraitImplementationDecl>(&s); impl && !disabled(impl->condition)) {
                members(impl->body.members, generic, impl->condition);
            }
        }
    public:
        inline GenericBodyChecks(const NameIndex& index, const AST& tree, const std::map<FileID, FileNames>& names, const Interner& interner,
                                 const Exposures& exposures, const std::set<std::size_t>& variants, const EvaluateCondition& evaluateCondition,
                                 const ArgumentTypes& argumentTypes, const EquivalentTypes& equivalentTypes,
                                 const DuplicatesImplicitly& duplicatesImplicitly, const UnboundOperands& unboundOperands,
                                 const InspectReflection& inspectReflection, const BindReflection& bindReflection,
                                 const CountPackIterations& countPackIterations, std::vector<Diagnostic>& diagnostics,
                                 std::vector<Diagnostic>& writes)
            : index(index), tree(tree), allNames(names), names(names.at(tree.file)), interner(interner), exposures(exposures), variants(variants),
              evaluateCondition(evaluateCondition), argumentTypes(argumentTypes), equivalentTypes(equivalentTypes),
              duplicatesImplicitly(duplicatesImplicitly), unboundOperands(unboundOperands), inspectReflection(inspectReflection),
              bindReflection(bindReflection), countPackIterations(countPackIterations),
              diagnostics(diagnostics), writes(writes) {
            for (const auto& use : this->names.uses) if (use.expansion) expansionRanges.push_back(*use.expansion);
            std::ranges::sort(expansionRanges, [](SourceRange a, SourceRange b) {
                return a.begin < b.begin || (a.begin == b.begin && a.end > b.end);
            });
            expansionRanges.erase(std::unique(expansionRanges.begin(), expansionRanges.end()), expansionRanges.end());
        }

        static inline void check(const NameIndex& index, const std::map<FileID, FileNames>& names,
                                 const Interner& interner, const Exposures& exposures, const EvaluateCondition& evaluateCondition,
                                 const ArgumentTypes& argumentTypes, const EquivalentTypes& equivalentTypes,
                                 const DuplicatesImplicitly& duplicatesImplicitly, const UnboundOperands& unboundOperands,
                                 const InspectReflection& inspectReflection, const BindReflection& bindReflection,
                                 const CountPackIterations& countPackIterations, ProgramTypes& result) {
            std::set<std::size_t> variants;
            for (const auto& [key, members] : index.members)
                if (members.enumeration) for (const auto& [name, target] : members.names)
                    if (target.kind == "variant") variants.insert(name.index);
            std::vector<Diagnostic> definitions;
            for (const auto& [file, input] : index.files) {
                GenericBodyChecks checker(index, input->ast, names, interner, exposures, variants, evaluateCondition, argumentTypes,
                    equivalentTypes, duplicatesImplicitly, unboundOperands, inspectReflection, bindReflection, countPackIterations,
                    definitions, result.definitionWrites);
                for (auto decl : input->ast.declarations) checker.declaration(decl, false);
            }
            publish(definitions, result.diagnostics);
        }

        // Only diagnostics proved at the definition supersede specializations.
        // Other diagnostics retain their individual arguments and call sites.
        static inline void publish(const std::vector<Diagnostic>& definitions, std::vector<Diagnostic>& output) {
            if (definitions.empty()) return;
            std::set<std::pair<SourceRange, std::string_view>> sites;
            for (const auto& d : definitions) sites.emplace(d.range, d.code);
            std::erase_if(output, [&](const Diagnostic& d) { return sites.contains({d.range, d.code}); });
            output.insert(output.end(), definitions.begin(), definitions.end());
        }
    };
} // namespace AOO::Frontend