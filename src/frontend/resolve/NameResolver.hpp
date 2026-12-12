#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "NameIndex.hpp"
#include "builtinNames.hpp"

namespace AOO {
    struct NameResolver {
        inline NameResolver(const ProgramFile& input, const NameIndex& declarations, const Interner& names) :
            file(input),
            index(declarations),
            interner(names),
            scope(index.graph.files.at(file.ast.file))
        {}

        inline FileNames resolve() && {
            result.expressions.resize(file.ast.exprs.size());
            result.types.resize(file.ast.types.size());
            for (const auto& [position, use] : scope.uses) {
                auto target = use.target ? index.describe(*use.target, use.name.at.source, NameStatus::Import) : NameTarget{NameStatus::Error};
                target.binding.reset();
                result.uses.push_back({use.name.symbol, use.name.at.source, use.declaration, target});
            }
            locals.emplace_back();
            walk(file.ast.declarations);
            return std::move(result);
        }

    private:
        const ProgramFile& file;
        const NameIndex& index;
        const Interner& interner;
        const FileScope& scope;
        FileNames result;
        std::vector<SymbolTable<NameTarget>> locals;
        std::size_t lambdaBoundary = 0;
        bool traitBody = false;
        std::vector<SymbolTable<NameTarget>> labels;
        ASTRef owner = DeclID{0};
        std::optional<std::size_t> declarator;

        inline std::string spelling(Symbol name) const { return std::string(interner.text(name)); }

        inline NameTarget lookup(Symbol name) const {
            NameTarget missing;
            for (std::size_t i = locals.size(); i > 0; --i) {
                const auto& frame = locals[i - 1];
                if (const auto found = frame.find(name); found != frame.end()) {
                    if (i > lambdaBoundary || found->second.kind == "alias" || found->second.kind == "comptime-parameter") return found->second;
                    if (!missing.outsideLambda) missing.outsideLambda = found->second.binding;
                }
            }
            if (const auto found = scope.imports.find(name); found != scope.imports.end())
                return index.describe(found->second, scope.importSites.at(name), NameStatus::Import);
            const auto& module = index.graph.modules[scope.module.index];
            if (const auto found = module.names.find(name); found != module.names.end())
                return index.describe(found->second, module.nameSites.at(name), NameStatus::Declaration);
            if (scope.invalidImports.contains(name)) return {NameStatus::Error};
            if (detail::isPrimitiveTypeName(interner.text(name))) return {NameStatus::Builtin, "type"};
            return missing;
        }

        inline void error(SourceRange at, std::string code, std::string message, std::optional<SourceRange> prior = {}) {
            if (!file.hasError(at)) result.diagnostics.push_back({std::move(code), std::move(message), at, prior});
        }

        inline void bind(const std::optional<SpelledName>& name, std::string_view kind, std::optional<ModuleBinding> identity = {}) {
            if (!name || file.hasError(name->at.source)) return;
            const auto previous = lookup(name->symbol);
            if (previous.status != NameStatus::None && previous.status != NameStatus::Error) {
                error(name->at.source, "resolve.shadowing", "'" + spelling(name->symbol) + "' is already visible here.", previous.binding);
                return;
            }
            locals.back().emplace(name->symbol, NameTarget{NameStatus::Local, kind, identity, name->at.source});
        }

        inline std::size_t record(const SpelledName& name, NameTarget target) {
            const auto entry = result.uses.size();
            result.uses.push_back({name.symbol, name.at.source, owner, target, declarator});
            return entry;
        }

        inline void primary(const SpelledName& name, NameTarget target) {
            setPrimary(record(name, target));
        }

        inline void deferredOperation(SourceRange range, std::string_view kind) {
            const auto entry = result.uses.size();
            result.uses.push_back({{}, range, owner, {NameStatus::Deferred, kind}, declarator});
            setPrimary(entry);
        }
        inline void setPrimary(std::size_t entry) {
            if (const auto* id = std::get_if<ExprID>(&owner)) result.expressions[id->index].push_back(entry);
            if (const auto* id = std::get_if<TypeID>(&owner)) result.types[id->index].push_back(entry);
        }

        static inline std::optional<std::size_t> lastEntry(const std::vector<std::size_t>& entries) {
            return entries.empty() ? std::nullopt : std::optional{entries.back()};
        }
        inline std::optional<std::size_t> entry(ExprID id) const { return lastEntry(result.expressions[id.index]); }
        inline std::optional<std::size_t> entry(TypeID id) const { return lastEntry(result.types[id.index]); }
        inline std::optional<std::size_t> entry(TypeOrExpr id) const {
            return std::visit([&](auto node) { return entry(node); }, id);
        }

        template<typename Action>
        inline void nested(Action action) {
            locals.emplace_back();
            action();
            locals.pop_back();
        }

        template<typename T>
        inline void walk(const T& value) {
            if constexpr (requires { value.visitFields([](auto, const auto&) {}); }) {
                value.visitFields([&](std::string_view field, const auto& child) {
                    if (field != "errors") walk(child);
                });
            }
        }

        inline void walk(const ErrorSyntax&) {}
        inline void walk(const SpelledName&) {}
        inline void walk(const ImportDecl&) {}

        template<typename T>
        inline void walk(const std::optional<T>& item) { if (item) walk(*item); }

        template<typename T>
        inline void walk(const std::vector<T>& items) { for (const auto& item : items) walk(item); }

        template<typename... T>
        inline void walk(const std::variant<T...>& value) {
            std::visit([&](const auto& item) { walk(item); }, value);
        }

        template<typename ID, typename Arena>
        inline void walkNode(ID id, const Arena& arena) {
            const auto outer = std::exchange(owner, id);
            walk(arena[id.index].syntax);
            owner = outer;
        }
        inline void walk(DeclID id) { walkNode(id, file.ast.decls); }
        inline void walk(StmtID id) { walkNode(id, file.ast.stmts); }
        inline void walk(ExprID id) { walkNode(id, file.ast.exprs); }
        inline void walk(TypeID id) { walkNode(id, file.ast.types); }
        inline void walk(PatternID id) { walkNode(id, file.ast.patterns); }

        inline void walk(const NameExpr& expr) {
            if (expr.name) {
                auto target = lookup(expr.name->symbol);
                if (interner.text(expr.name->symbol) == "true" || interner.text(expr.name->symbol) == "false")
                    target = {NameStatus::Builtin, "literal"};
                if (expr.compiler) target = {NameStatus::Deferred, "compiler"};
                if (expr.cRoot) {
                    error(expr.name->at.source, "resolve.c-path", "Import the C declaration before using it in code.");
                    target = {NameStatus::Error, "C"};
                }
                primary(*expr.name, target);
            }
            walk(expr.arguments);
        }
        inline void walk(const LiteralExpr& literal) {
            const auto word = interner.text(literal.spelling);
            if (word != "self" && word != "true" && word != "false" && word != "void") return;
            const auto& node = file.ast.exprs[std::get<ExprID>(owner).index];
            const bool receiver = word == "self";
            auto target = receiver ? lookup(literal.spelling) : NameTarget{NameStatus::Builtin, "literal"};
            if (receiver && target.status == NameStatus::None) {
                error(node.source, "resolve.receiver", "No receiver is visible here.");
                target.status = NameStatus::Error;
            }
            primary({{node.source, node.origin}, literal.spelling}, target);
        }
        inline void walk(const NamedType& type) {
            if (type.name) {
                if (type.cRoot) error(type.name->at.source, "resolve.c-path", "Import the C declaration before using it in code.");
                primary(*type.name, type.cRoot ? NameTarget{NameStatus::Error, "C"} : lookup(type.name->symbol));
            }
            walk(type.arguments);
        }
        inline void walk(const BuiltinType& type) {
            const auto& node = file.ast.types[std::get<TypeID>(owner).index];
            primary({{node.source, node.origin}, type.spelling}, {NameStatus::Builtin, "type"});
        }
        inline void walk(const GroupType& type) {
            walk(type.type);
            if (const auto use = entry(type.type)) setPrimary(*use);
        }
        inline void walk(const GroupExpr& expr) {
            walk(expr.expression);
            if (const auto use = entry(expr.expression)) setPrimary(*use);
        }
        inline void walk(const TypeOperandExpr& expr) {
            walk(expr.type);
            if (const auto use = entry(expr.type)) setPrimary(*use);
        }

        inline NameTarget follow(const NameTarget& base, const SpelledName& name) {
            const auto word = interner.text(name.symbol);
            if (base.status == NameStatus::Error) return base;
            if (base.identity && std::holds_alternative<ModuleID>(*base.identity)) {
                const auto id = std::get<ModuleID>(*base.identity);
                const auto& module = index.graph.modules[id.index];
                const auto step = module.lookupPathStep(name.symbol, id == scope.module);
                if (const auto* binding = std::get_if<ModuleBinding>(&step)) {
                    if (std::holds_alternative<ModuleID>(*binding)) return {NameStatus::Declaration, "module", *binding};
                    return index.describe(*binding, module.nameSites.at(name.symbol), NameStatus::Declaration);
                }
                const auto reason = std::get<ModulePathError>(step);
                if (reason == ModulePathError::Ambiguous) {
                    error(
                        name.at.source,
                        "resolve.ambiguous-path",
                        "'" + spelling(name.symbol) + "' names both a submodule and a visible declaration. Use 'import module' or 'import' with an alias to select one."
                    );
                }
                else if (reason == ModulePathError::Missing) {
                    error(name.at.source, "resolve.path-item", "The module has no visible declaration or submodule named '" + spelling(name.symbol) + "'.");
                }
                return {NameStatus::Error};
            }
            if (base.kind == "field" || base.kind == "variant" || base.kind == "method") {
                const bool reflection = (word == "type" && base.kind == "method")
                    || (
                        base.kind == "field"
                        && (word == "Type" || word == "name" || word == "index" || word == "offset" || word == "is_public")
                    )
                    || (base.kind == "variant" && (word == "PayloadType" || word == "tag" || word == "name"));
                if (reflection) return {NameStatus::Deferred, "reflection"};
                error(name.at.source, "resolve.member-path", "A " + std::string(base.kind) + " has no declaration named '" + spelling(name.symbol) + "'.");
                return {NameStatus::Error};
            }
            if (word == "type" || word == "trait" || word == "enum" || base.kind == "reflection")
                return {NameStatus::Deferred, "reflection"};
            if (base.identity && std::holds_alternative<DeclarationRef>(*base.identity)) {
                const auto ref = std::get<DeclarationRef>(*base.identity);
                const auto table = index.members.find({ref.file, ref.declaration.index});
                if (table != index.members.end()) {
                    const auto member = table->second.names.find(name.symbol);
                    if (member != table->second.names.end()) return member->second;
                    if (table->second.complete) {
                        error(name.at.source, "resolve.type-member", "The type has no member named '" + spelling(name.symbol) + "'.");
                        return {NameStatus::Error};
                    }
                }
            }
            return {NameStatus::Deferred, "type-dependent"};
        }

        static inline bool typeReflectionItem(std::string_view name) {
            static constexpr std::string_view items[] = {
                "size",
                "align",
                "dup_auto",
                "dup_void",
                "needs_destroy",
                "is_named",
                "name",
                "module",
                "args",
                "is_mutable",
                "is_nullable",
                "is_array",
                "is_slice",
                "is_pointer",
                "is_enum",
                "is_compound",
                "is_closure",
                "is_function",
                "is_iterator",
                "is_trait_pointer",
                "is_range",
                "is_inclusive",
                "ElementType",
                "len",
                "fields",
                "ReturnType",
                "is_noreturn",
                "params",
                "captures",
                "YieldType",
                "ElementTrait",
                "is_element_mutable"
            };
            return std::ranges::find(items, name) != std::end(items);
        }

        template<typename Path>
        inline void path(const Path& value) {
            walk(value.base);
            if (value.segment.name) {
                NameTarget target{NameStatus::Deferred, "type-dependent"};
                if (const auto prior = entry(value.base)) {
                    const auto& base = result.uses[*prior];
                    if (base.target.status == NameStatus::None) {
                        error(base.range, "resolve.path-start", "No name '" + spelling(*base.name) + "' is visible at the start of this path.");
                        target = {NameStatus::Error};
                    }
                    else if (
                        base.target.kind == "reflection"
                        && base.name
                        && interner.text(*base.name) == "type"
                        && !typeReflectionItem(interner.text(value.segment.name->symbol))
                    ) {
                        error(value.segment.name->at.source, "resolve.reflection-item", "The type reflection namespace has no item named '" + spelling(value.segment.name->symbol) + "'.");
                        target = {NameStatus::Error};
                    }
                    else target = follow(base.target, *value.segment.name);
                }
                primary(*value.segment.name, target);
            }
            if (value.segment.operation) deferredOperation(value.segment.operation->at.source, "operator");
            walk(value.segment.arguments);
            walk(value.segment.operation);
        }
        inline void walk(const PathExpr& expr) { path(expr); }
        inline void walk(const PathType& type) { path(type); }

        inline void walk(const MemberExpr& expr) {
            walk(expr.operand);
            if (expr.member.name) primary(*expr.member.name, {NameStatus::Deferred, "member"});
            if (expr.member.operation) deferredOperation(expr.member.operation->at.source, "operator");
            walk(expr.member.arguments);
            walk(expr.member.operation);
            walk(expr.handle);
            if (expr.handle) deferredOperation(file.ast.exprs[expr.handle->index].source, "member-handle");
        }

        inline void walk(const IndexExpr& expr) {
            walk(expr.operand);
            walk(expr.index);
            if (const auto base = entry(expr.operand); base && result.uses[*base].target.kind == "pack") {
                deferredOperation(file.ast.exprs[std::get<ExprID>(owner).index].source, "pack-element");
            }
        }

        inline void walk(const InitializerItem& item) {
            if (item.field) {
                record(*item.field, {NameStatus::Deferred, "field"});
                if (!item.value && !item.useDefault && item.errors.empty()) record(*item.field, lookup(item.field->symbol));
            }
            walk(item.value);
            walk(item.repeat);
        }

        inline void walk(const Argument& arg) {
            if (arg.name) record(*arg.name, {NameStatus::Deferred, "named-argument"});
            walk(arg.value);
        }
        inline void walk(const ComptimeArgument& arg) {
            if (arg.name) record(*arg.name, {NameStatus::Deferred, "named-argument"});
            walk(arg.value);
        }

        inline void walk(const ComptimeParameter& param) {
            walk(param.constraint);
            walk(param.defaults);
            bind(param.name, param.pack ? "pack" : "comptime-parameter");
        }
        inline void walk(const Parameter& param) {
            walk(param.type);
            walk(param.defaults);
            bind(param.name, param.receiver ? "receiver" : param.pack ? "pack" : "parameter");
        }

        template<typename Fn>
        inline void callable(const Fn& fn) {
            nested([&] {
                for (const auto& param : fn.parameters.items)
                    if (param.receiver) bind(param.name, "receiver");
                walk(fn.comptimeParameters);
                walk(fn.result);
                if constexpr (requires { fn.operation; }) walk(fn.operation);
                walk(fn.condition);
                for (const auto& param : fn.parameters.items)
                    if (!param.receiver) walk(param);
                if constexpr (requires { fn.contracts; }) walk(fn.contracts);
                walk(fn.body);
            });
        }
        inline void walk(const FunctionDecl& fn) {
            if (locals.size() == 1 && scope.module.index == 0 && fn.name && interner.text(fn.name->symbol) == "main") {
                if (!fn.parameters.items.empty()) error(fn.parameters.at.source, "resolve.entry-parameters", "The entry point takes no parameters.");
                const auto& type = file.ast.types[fn.result.index];
                const auto* named = std::get_if<NamedType>(&type.syntax);
                const auto* builtin = std::get_if<BuiltinType>(&type.syntax);
                const bool wrongPrimitive = named
                    && named->name
                    && detail::isPrimitiveTypeName(interner.text(named->name->symbol))
                    && interner.text(named->name->symbol) != "i32";
                if ((builtin && interner.text(builtin->spelling) != "i32") || wrongPrimitive) error(type.source, "resolve.entry-result", "The entry point must return i32.");
            }
            callable(fn);
        }
        inline void walk(const OperatorDecl& fn) { callable(fn); }
        inline void walk(const PartialVoid& contract) {
            for (std::size_t i = 0; i < contract.path.size(); ++i) {
                const auto& name = contract.path[i];
                record(name, i == 0 ? lookup(name.symbol) : NameTarget{NameStatus::Deferred, "field"});
            }
        }

        inline void walk(const FunctionType& type) {
            nested([&] { walk(type.result); walk(type.parameters); });
        }
        inline void walk(const ClosureType& type) {
            walk(type.captures);
            nested([&] { walk(type.result); walk(type.parameters); });
        }

        inline void walk(const TypeDecl& type) {
            nested([&] { walk(type.parameters); walk(type.condition); walk(type.body); });
        }
        inline void walk(const EnumDecl& type) {
            nested([&] { walk(type.parameters); walk(type.trait); walk(type.tagType); walk(type.condition); walk(type.body); });
        }
        inline void walk(const TypeOf& type) {
            const auto& node = file.ast.exprs[type.expression.index];
            const auto* literal = std::get_if<LiteralExpr>(&node.syntax);
            if (traitBody && literal && interner.text(literal->spelling) == "self" && lookup(literal->spelling).status == NameStatus::None) {
                const auto outer = std::exchange(owner, type.expression);
                primary({{node.source, node.origin}, literal->spelling}, {NameStatus::Deferred, "type-dependent"});
                owner = outer;
            }
            else walk(type.expression);
        }
        inline void walk(const TraitDecl& trait) {
            const auto saved = std::exchange(traitBody, true);
            nested([&] { walk(trait.parameters); walk(trait.body); });
            traitBody = saved;
        }
        inline void walk(const AliasDecl& alias) {
            nested([&] { walk(alias.parameters); walk(alias.target); });
        }
        inline void walk(const TraitImplementationDecl& impl) {
            nested([&] {
                walk(impl.target);
                NameTarget target;
                bool first = true;
                for (const auto& part : impl.trait) {
                    if (part.name) {
                        target = first ? lookup(part.name->symbol) : follow(target, *part.name);
                        record(*part.name, target);
                    }
                    walk(part.arguments);
                    first = false;
                }
                walk(impl.condition);
                walk(impl.body);
            });
        }
        template<typename T>
        inline void implicitReceiver(const T& decl) {
            nested([&] {
                bind(decl.receiver, "receiver");
                walk(decl.body);
            });
        }
        inline void walk(const DestructorDecl& decl) { implicitReceiver(decl); }

        inline void variables(const VariableDecl& decl, bool local) {
            const bool parametric = std::ranges::any_of(decl.declarators, [](const auto& item) { return item.comptimeParameters.has_value(); });
            if (!parametric) walk(decl.type);
            for (std::size_t i = 0; i < decl.declarators.size(); ++i) {
                const auto& item = decl.declarators[i];
                if (local && item.comptimeParameters) bind(item.name, "constant");
                nested([&] {
                    walk(item.comptimeParameters);
                    if (parametric) {
                        // A comma declaration shares one type subtree across distinct parameter scopes.
                        const auto prior = declarator;
                        if (decl.declarators.size() > 1) declarator = i;
                        walk(decl.type);
                        declarator = prior;
                    }
                    walk(item.initializer);
                });
                if (local && !item.comptimeParameters) bind(item.name, "variable");
            }
        }
        inline void walk(const VariableDecl& decl) { variables(decl, false); }
        inline void localDeclaration(DeclID id) {
            const auto& syntax = file.ast.decls[id.index].syntax;
            if (const auto* decl = std::get_if<VariableDecl>(&syntax)) {
                const auto outer = std::exchange(owner, id);
                variables(*decl, true);
                owner = outer;
            }
            else {
                walk(id);
                if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                    if (alias->trait) bind(alias->name, "alias", DeclarationRef{file.ast.file, id});
                    else bind(alias->name, "alias");
                }
            }
        }
        inline void walk(const DeclarationStmt& stmt) { localDeclaration(stmt.declaration); }
        inline void walk(const BlockStmt& block) { nested([&] { walk(block.statements); }); }

        inline void walk(const DestructuringStmt& stmt) {
            walk(stmt.initializer);
            SymbolTable<SourceRange> fields;
            for (const auto& slot : stmt.bindings) {
                const auto [name, field] = stmt.names(slot);
                if (field && !stmt.positional) {
                    const auto [previous, inserted] = fields.emplace(field->symbol, field->at.source);
                    if (!inserted)
                        error(field->at.source, "resolve.duplicate-destructuring-field", "This field was already selected.", previous->second);
                }
                if (name) bind(*name, "destructuring");
            }
        }

        template<typename Action>
        inline void labeled(const std::optional<SpelledName>& label, std::string_view kind, Action action) {
            labels.emplace_back();
            if (label) {
                for (const auto& frame : labels) {
                    if (const auto it = frame.find(label->symbol); it != frame.end()) {
                        error(label->at.source, "resolve.label-shadowing", "This label is already active.", it->second.binding);
                        break;
                    }
                }
                labels.back().emplace(label->symbol, NameTarget{NameStatus::Local, kind, {}, label->at.source});
            }
            action();
            labels.pop_back();
        }
        inline void jump(const std::optional<SpelledName>& label, bool loopOnly) {
            if (!label) return;
            for (auto it = labels.rbegin(); it != labels.rend(); ++it) {
                if (const auto dest = it->find(label->symbol); dest != it->end()) {
                    record(*label, dest->second);
                    if (loopOnly && dest->second.kind != "loop-label")
                        error(label->at.source, "resolve.continue-label", "A continue label must name a loop.", dest->second.binding);
                    return;
                }
            }
            record(*label, {NameStatus::Error});
            error(label->at.source, "resolve.unknown-label", "No active statement has this label.");
        }
        inline void walk(const ContinueStmt& stmt) { jump(stmt.label, true); }
        inline void walk(const BreakStmt& stmt) { jump(stmt.label, false); walk(stmt.value); }
        inline void walk(const UnwrapHandler& handler) {
            jump(handler.label, handler.action && interner.text(*handler.action) == "continue");
            walk(handler.value);
            walk(handler.match);
            walk(handler.block);
        }

        template<typename If>
        inline void branches(const If& choice) {
            labeled(
                choice.label,
                "if-label",
                [&] {
                    walk(choice.head.type);
                    walk(choice.head.condition);
                    nested([&] { bind(choice.head.name, "unwrap"); walk(choice.thenBranch); });
                    nested([&] { walk(choice.otherwise); });
                }
            );
        }
        inline void walk(const IfStmt& stmt) { branches(stmt); }
        inline void walk(const IfExpr& expr) { branches(expr); }
        inline void walk(const IteratorFor& head) {
            walk(head.type);
            walk(head.iterable);
            bind(head.name, "loop-variable");
        }
        inline void walk(const CStyleFor& head) {
            if (head.initializer) {
                if (const auto* id = std::get_if<DeclID>(&*head.initializer)) localDeclaration(*id);
                else walk(std::get<ExprID>(*head.initializer));
            }
            walk(head.condition);
            walk(head.step);
        }
        inline void walk(const ForStmt& stmt) {
            labeled(stmt.label, "loop-label", [&] { nested([&] { walk(stmt.head); walk(stmt.body); }); });
        }

        inline void walk(const MatchExpr& expr) {
            walk(expr.scrutinee);
            labeled(expr.label, "match-label", [&] { walk(expr.body); });
        }
        inline const SpelledName* payload(ExprID expr) {
            const auto* call = std::get_if<CallExpr>(&file.ast.exprs[expr.index].syntax);
            if (!call || call->arguments.items.size() != 1) return nullptr;
            const auto& arg = call->arguments.items.front();
            if (!arg.value || arg.name || arg.expansion) return nullptr;
            const auto* name = std::get_if<NameExpr>(&file.ast.exprs[arg.value->index].syntax);
            if (!name || !name->name || name->arguments) return nullptr;
            walk(call->callee);
            return &*name->name;
        }
        inline void walk(const MatchArm& arm) {
            std::optional<SpelledName> binding;
            bool first = true;
            for (const auto id : arm.patterns) {
                const auto* pattern = std::get_if<OperandPattern>(&file.ast.patterns[id.index].syntax);
                if (!pattern) continue;
                const auto* name = payload(pattern->expression);
                if (!name) walk(pattern->expression);
                if (first && name) binding = *name;
                if (!first && ((name != nullptr) != binding.has_value() || (name && name->symbol != binding->symbol)))
                    error(file.ast.patterns[id.index].source, "resolve.pattern-bindings", "Every alternative of an arm must bind the same names.");
                first = false;
            }
            nested([&] { bind(binding, "match-payload"); walk(arm.body); });
        }

        inline void walk(const LambdaExpr& expr) {
            for (const auto& capture : expr.captures.items) {
                walk(capture.type);
                walk(capture.initializer);
                if (!capture.initializer && capture.name && capture.errors.empty()) {
                    const auto target = lookup(capture.name->symbol);
                    record(*capture.name, target);
                    if (target.status == NameStatus::None)
                        error(capture.name->at.source, "resolve.capture", "No variable named '" + spelling(capture.name->symbol) + "' is visible to capture.");
                }
            }
            walk(expr.result);
            for (const auto& param : expr.parameters.items) {
                walk(param.type);
                walk(param.defaults);
            }
            const auto outer = std::exchange(lambdaBoundary, locals.size());
            auto outerLabels = std::exchange(labels, {});
            nested([&] {
                for (const auto& capture : expr.captures.items) bind(capture.name, "capture");
                for (const auto& param : expr.parameters.items) bind(param.name, param.pack ? "pack" : "parameter");
                walk(expr.body);
            });
            lambdaBoundary = outer;
            labels = std::move(outerLabels);
        }
    };
} // namespace AOO