#pragma once

#include "reflection.hpp"
#include "syntax/CompilerIdentifiers.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "NameIndex.hpp"
#include "builtinNames.hpp"

namespace AOO::Frontend {
    struct NameResolver {
        inline NameResolver(const ProgramFile& input, const NameIndex& declarations, const Interner& names, bool recordAliasScopes,
            bool recordBindings = false, std::optional<std::size_t> cursor = {}) :
            file(input),
            index(declarations),
            interner(names),
            scope(index.graph.files.at(file.ast.file)),
            recordAliasScopes(recordAliasScopes || recordBindings),
            recordBindings(recordBindings), cursor(cursor)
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
            walk(file.ast.compilerStatements);
            return std::move(result);
        }

    private:
        const ProgramFile& file;
        const NameIndex& index;
        const Interner& interner;
        const FileScope& scope;
        bool recordAliasScopes;
        bool recordBindings;
        std::optional<std::size_t> cursor;
        FileNames result;
        std::vector<SymbolTable<NameTarget>> locals;
        std::size_t lambdaBoundary = 0;
        std::set<SourceRange> comptimePacks;
        bool traitBody = false;
        std::vector<SymbolTable<NameTarget>> labels;
        struct Boundary {
            SourceRange range;
            std::optional<SpelledName> label;
        };
        std::vector<Boundary> expansions;
        std::map<std::size_t, std::vector<SourceRange>> reflectionDependencies;
        bool wholePack = false;
        ASTRef owner = DeclID{0};
        std::optional<ASTRef> directModuleRoot;
        std::optional<std::size_t> declarator;
        std::optional<std::size_t> aliasScope;
        std::optional<SourceRange> localVisibility;

        inline std::string spelling(Symbol name) const { return std::string(interner.text(name)); }

        inline NameTarget importedModule(Symbol name) const {
            if (const auto found = scope.imports.find(name); found != scope.imports.end() && std::holds_alternative<ModuleID>(found->second))
                return index.describe(found->second, scope.importSites.at(name), NameStatus::Import);
            return {};
        }

        inline NameTarget lookup(Symbol name) const {
            NameTarget missing;
            for (std::size_t i = locals.size(); i > 0; --i) {
                const auto& frame = locals[i - 1];
                if (const auto found = frame.find(name); found != frame.end()) {
                    const auto& binding = found->second;
                    if (i > lambdaBoundary || binding.kind == "alias" || binding.kind == "comptime-parameter"
                        || (binding.kind == "pack" && binding.binding && comptimePacks.contains(*binding.binding))) return binding;
                    if (!missing.outsideLambda) missing.outsideLambda = found->second.binding;
                }
            }
            if (const auto found = scope.imports.find(name); found != scope.imports.end())
                return index.describe(found->second, scope.importSites.at(name), NameStatus::Import);
            if (const auto found = scope.names.find(name); found != scope.names.end())
                return index.describe(found->second, scope.nameSites.at(name), NameStatus::Declaration);
            if (scope.invalidImports.contains(name)) return {NameStatus::Error};
            if (detail::isPrimitiveTypeName(interner.text(name))) return {NameStatus::Builtin, "type"};
            return missing;
        }

        inline NameTarget lookupPathRoot(Symbol name) const {
            if (interner.text(name) == "#target") {
                const auto& modules = index.graph.modules.front().children;
                if (auto it = modules.find(name); it != modules.end())
                    return {NameStatus::Declaration, "compiler", ModuleBinding{it->second}};
            }
            if (interner.text(name) == "module")
                return {NameStatus::Declaration, "current-module", ModuleBinding{scope.module}};
            if (directModuleRoot == owner) {
                auto module = importedModule(name);
                if (module.status != NameStatus::None) return module;
            }
            return lookup(name);
        }

        inline void error(SourceRange at, std::string code, std::string message, std::optional<SourceRange> prior = {}, std::string help = {}) {
            if (file.hasError(at)) return;
            Diagnostic diagnostic{std::move(code), std::move(message), at};
            if (prior) diagnostic.related.push_back({*prior, "Previous binding"});
            diagnostic.help = std::move(help);
            result.diagnostics.push_back(std::move(diagnostic));
        }

        static inline bool sharesModuleName(std::string_view kind) {
            return kind == "variable" || kind == "parameter" || kind == "capture" || kind == "loop-variable"
                || kind == "match-payload" || kind == "unwrap" || kind == "destructuring";
        }

        static inline bool isImportedModule(const NameTarget& target) {
            return target.status == NameStatus::Import && target.identity && std::holds_alternative<ModuleID>(*target.identity);
        }

        inline void bind(const std::optional<SpelledName>& name, std::string_view kind, std::optional<ModuleBinding> identity = {},
            bool reflectionHandle = false, bool ownsValue = true, std::string_view warningKind = {}) {
            if (name && cursor == name->at.source.begin) result.cursorIntroducesName = true;
            if (!name || file.hasError(name->at.source)) return;
            const auto previous = lookup(name->symbol);
            if (previous.status != NameStatus::None && previous.status != NameStatus::Error
                && !(isImportedModule(previous) && sharesModuleName(kind) && !reflectionHandle)) {
                error(name->at.source, "resolve.shadowing", diagnosticCode(spelling(name->symbol)) + " is already visible here.", previous.binding);
                return;
            }
            locals.back().emplace(name->symbol, NameTarget{NameStatus::Local, kind, identity, name->at.source});
            if (recordBindings) {
                auto at = localVisibility.value_or(SourceRange{file.ast.file, 0, file.sourceBytes.size()});
                at.begin = std::max(at.begin, name->at.source.end);
                result.bindings.push_back({*name, warningKind.empty() ? kind : warningKind, owner, ownsValue, at,
                    kind == "alias" || kind == "comptime-parameter" || comptimePacks.contains(name->at.source)});
            }
            if (recordAliasScopes && kind == "alias" && identity) {
                result.localAliases.push_back({name->symbol, std::get<DeclarationRef>(*identity), aliasScope});
                aliasScope = result.localAliases.size() - 1;
            }
        }

        inline std::size_t record(const SpelledName& name, NameTarget target) {
            if (cursor == name.at.source.begin)
                for (auto frame = locals.rbegin(); frame != locals.rend(); ++frame)
                    for (const auto& [symbol, binding] : *frame) {
                        const auto visible = lookup(symbol);
                        if (visible.status == NameStatus::Local) result.cursorBindings.try_emplace(symbol, visible);
                    }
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

        inline SourceRange nodeRange(ASTRef node) const {
            return std::visit([&](auto id) {
                using ID = decltype(id);
                if constexpr (std::is_same_v<ID, DeclID>) return file.ast.decls[id.index].source;
                else if constexpr (std::is_same_v<ID, StmtID>) return file.ast.stmts[id.index].source;
                else if constexpr (std::is_same_v<ID, ExprID>) return file.ast.exprs[id.index].source;
                else if constexpr (std::is_same_v<ID, TypeID>) return file.ast.types[id.index].source;
                else return file.ast.patterns[id.index].source;
            }, node);
        }

        inline SourceRange bodyRange(BodySyntax body) const {
            return std::visit([&](auto id) { return nodeRange(id); }, body);
        }

        template<typename Action>
        inline void nested(Action action, std::optional<SourceRange> range = {}) {
            const auto priorAliases = aliasScope;
            const auto priorVisibility = localVisibility;
            if (recordBindings) localVisibility = range ? *range : nodeRange(owner);
            locals.emplace_back();
            action();
            locals.pop_back();
            aliasScope = priorAliases;
            localVisibility = priorVisibility;
        }

        template<typename T>
        inline void walk(const T& value) {
            if constexpr (requires { value.visitFields([](auto, const auto&) {}); }) {
                value.visitFields([&](std::string_view field, const auto& child) {
                    if (field != "errors" || recordBindings) walk(child);
                });
            }
        }

        inline void unknownNames() {
            if (!recordBindings) return;
            result.unknownNames = true;
            for (std::size_t i = locals.size(); i > 0; --i)
                for (const auto& [name, target] : locals[i - 1])
                    if (target.binding && (i > lambdaBoundary || lookup(name).binding == target.binding))
                        result.possiblyUsedBindings.insert(*target.binding);
        }

        inline void walk(const ErrorSyntax&) { unknownNames(); }
        inline void walk(const Hole&) { unknownNames(); }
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
        inline void walkNode(ID id, const Arena& arena, bool whole = false) {
            const auto outer = std::exchange(owner, id);
            const auto saved = std::exchange(wholePack, whole);
            const auto& node = arena[id.index];
            if constexpr (std::is_same_v<ID, ExprID>)
                if (aliasScope) result.expressionAliasScopes.insert_or_assign(id.index, *aliasScope);
            walk(node.syntax);
            if (recordBindings) walk(node.errors);
            if constexpr (std::is_same_v<ID, ExprID> || std::is_same_v<ID, TypeID>) {
                if (const auto name = entry(id); name && result.uses[*name].node == ASTRef{id})
                    bindSelection(*name, node.selection, whole);
                else if (node.selection)
                    error(node.selection->at.source, "resolve.pack-selection", "An expansion label must follow a pack.");
            }
            wholePack = saved;
            owner = outer;
        }
        inline void walk(DeclID id) { walkNode(id, file.ast.decls); }
        inline void walk(StmtID id) { walkNode(id, file.ast.stmts); }
        inline void walk(ExprID id) { walkNode(id, file.ast.exprs); }
        inline void walk(TypeID id) { walkNode(id, file.ast.types); }
        inline void walk(PatternID id) { walkNode(id, file.ast.patterns); }

        inline void walkPackOperand(TypeOrExpr operand, bool whole) {
            if (const auto* id = std::get_if<ExprID>(&operand)) walkNode(*id, file.ast.exprs, whole);
            else walkNode(std::get<TypeID>(operand), file.ast.types, whole);
        }

        inline void bindSelection(std::size_t index, const std::optional<SpelledName>& label, bool whole) {
            const auto kind = result.uses[index].target.kind;
            // A member selection is provisional until the receiver type is known.
            const auto& name = result.uses[index].name;
            const bool pack = kind == "pack" || kind == "reflection-pack"
                || (kind == "member" && name && this->index.fieldPackNames.contains(*name));
            if (!label && (!pack || whole || expansions.empty())) return;
            auto boundary = expansions.rbegin();
            if (label) {
                const NameTarget* target = nullptr;
                for (auto frame = labels.rbegin(); frame != labels.rend(); ++frame) {
                    if (const auto found = frame->find(label->symbol); found != frame->end()) {
                        target = &found->second;
                        break;
                    }
                }
                if (!target) {
                    record(*label, {NameStatus::Error});
                    error(label->at.source, "resolve.unknown-label", "No active expansion has this label.");
                    return;
                }
                record(*label, *target);
                if (target->kind != "expansion-label") {
                    error(label->at.source, "resolve.pack-label-target", "This label does not name an expansion.", target->binding);
                    return;
                }
                boundary = std::ranges::find_if(expansions | std::views::reverse, [&](const Boundary& frame) {
                    return frame.label && frame.label->at.source == target->binding;
                });
                if (!pack) {
                    error(label->at.source, "resolve.pack-selection", "An expansion label must follow a pack.");
                    return;
                }
            }
            if (boundary == expansions.rend()) return;
            auto& use = result.uses[index];
            use.expansion = boundary->range;
            result.expansionUses[boundary->range.begin].push_back(index);
            if (const auto found = reflectionDependencies.find(index); found != reflectionDependencies.end()) {
                for (const auto dependency : found->second) {
                    if (dependency.begin < boundary->range.begin && boundary->range.end <= dependency.end) continue;
                    error(label ? label->at.source : use.range, "resolve.pack-dependency", "A selected reflection pack may depend only on an enclosing expansion.");
                    break;
                }
            }
        }

        inline void walk(const NameExpr& expr) {
            if (expr.name) {
                auto target = lookupPathRoot(expr.name->symbol);
                if (interner.text(expr.name->symbol) == "true" || interner.text(expr.name->symbol) == "false")
                    target = {NameStatus::Builtin, "literal"};
                if (expr.compiler && !target.identity) target = {NameStatus::Deferred, "compiler"};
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
                error(node.source, "resolve.receiver", "No `self` receiver is visible here.");
                target.status = NameStatus::Error;
            }
            primary({{node.source, node.origin}, literal.spelling}, target);
        }
        inline void walk(const NamedType& type) {
            if (type.name) {
                if (type.cRoot) error(type.name->at.source, "resolve.c-path", "Import the C declaration before using it in code.");
                primary(*type.name, type.cRoot ? NameTarget{NameStatus::Error, "C"} : lookupPathRoot(type.name->symbol));
            }
            walk(type.arguments);
        }
        inline void walk(const BuiltinType& type) {
            const auto& node = file.ast.types[std::get<TypeID>(owner).index];
            primary({{node.source, node.origin}, type.spelling}, {NameStatus::Builtin, "type"});
        }
        inline void walk(const GroupType& type) {
            walkPackOperand(type.type, wholePack);
            if (const auto use = entry(type.type)) setPrimary(*use);
        }
        inline void walk(const GroupExpr& expr) {
            walkPackOperand(expr.expression, wholePack);
            if (const auto use = entry(expr.expression)) setPrimary(*use);
        }
        inline void walk(const TypeOperandExpr& expr) {
            walkPackOperand(expr.type, wholePack);
            if (const auto use = entry(expr.type)) setPrimary(*use);
        }

        inline NameTarget follow(const NameTarget& base, const SpelledName& name) {
            const auto word = interner.text(name.symbol);
            if (base.status == NameStatus::Error) return base;
            if (base.identity && std::holds_alternative<ModuleID>(*base.identity)) {
                const auto id = std::get<ModuleID>(*base.identity);
                const auto& module = index.graph.modules[id.index];
                const auto step = module.lookupPathStep(name.symbol, id == scope.module, base.kind == "current-module");
                if (const auto* binding = std::get_if<ModuleBinding>(&step)) {
                    auto target = std::holds_alternative<ModuleID>(*binding) ? NameTarget{NameStatus::Declaration, "module", *binding}
                        : index.describe(*binding, module.nameSites.at(name.symbol), NameStatus::Declaration);
                    if (module.reexportOrigins.contains(name.symbol)) target.qualifiedModule = id;
                    return target;
                }
                const auto reason = std::get<ModulePathError>(step);
                if (reason == ModulePathError::Ambiguous) {
                    error(
                        name.at.source,
                        "resolve.ambiguous-path",
                        diagnosticCode(spelling(name.symbol)) + " names both a submodule and a visible declaration.",
                        {},
                        "Use `import module` or `import` with an alias to select one."
                    );
                }
                else if (reason == ModulePathError::Missing) {
                    const auto printed = diagnosticCode(spelling(name.symbol));
                    if (const auto hidden = module.privateSites.find(name.symbol); hidden != module.privateSites.end() && !module.names.contains(name.symbol)) {
                        Diagnostic diagnostic{"resolve.path-item", printed + " is private to each file that declares it.", name.at.source};
                        for (auto at : hidden->second) diagnostic.related.push_back({at, "Private declaration"});
                        if (!file.hasError(name.at.source)) result.diagnostics.push_back(std::move(diagnostic));
                    }
                    else if (id != scope.module && module.names.contains(name.symbol)) {
                        error(name.at.source, "resolve.path-item", printed + " is public and can only be used in its module.",
                            module.nameSites.at(name.symbol), "Use `export` to make the declaration visible to other modules.");
                    }
                    else {
                        error(name.at.source, "resolve.path-item", (base.kind == "current-module"
                            ? "The current module has no public or exported declaration named "
                            : "The module has no visible declaration or submodule named ") + printed + ".");
                    }
                }
                return {NameStatus::Error};
            }
            if (base.kind == "field" || base.kind == "variant" || base.kind == "method") {
                const auto kind = base.kind == "field" ? HandleKind::Field : HandleKind::Variant;
                const bool reflection = base.kind == "method" ? word == "type" : reflectionHandleItem(kind, word) != nullptr;
                if (reflection) return {NameStatus::Deferred, "reflection"};
                error(name.at.source, "resolve.member-path", "A " + std::string(base.kind) + " has no declaration named " + diagnosticCode(spelling(name.symbol)) + ".");
                return {NameStatus::Error};
            }
            if (reflectionSpace(word) || base.kind == "reflection" || base.kind == "reflection-pack")
                return {NameStatus::Deferred, "reflection"};
            if (base.identity && std::holds_alternative<DeclarationRef>(*base.identity)) {
                const auto ref = std::get<DeclarationRef>(*base.identity);
                const auto table = index.members.find({ref.file, ref.declaration.index});
                if (table != index.members.end()) {
                    const auto member = table->second.names.find(name.symbol);
                    if (member != table->second.names.end()) return member->second;
                    if (table->second.complete) {
                        std::string help;
                        if (index.graph.visibilityOf(ref) == Visibility::Private) {
                            const auto& syntax = index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax;
                            const auto* record = std::get_if<TypeDecl>(&syntax);
                            const auto* enumeration = std::get_if<EnumDecl>(&syntax);
                            const auto owner = record ? record->name : enumeration ? enumeration->name : std::nullopt;
                            const auto& module = index.graph.modules[index.graph.files.at(ref.file).module.index];
                            if (owner && module.names.contains(owner->symbol))
                                help = "If this is a block of the module's " + diagnosticCode(spelling(owner->symbol)) + ", give it the same visibility as that type.";
                        }
                        error(name.at.source, "resolve.type-member", "The type has no member named " + diagnosticCode(spelling(name.symbol)) + ".", {}, std::move(help));
                        return {NameStatus::Error};
                    }
                }
            }
            return {NameStatus::Deferred, "type-dependent"};
        }

        inline void missingRoot(SourceRange at, Symbol key, const char* code) {
            const auto& module = index.graph.modules[scope.module.index];
            const auto word = spelling(key);
            if (!module.conflictingNames.contains(key)) {
                if (const auto shared = module.nameSites.find(key); shared != module.nameSites.end()) {
                    error(at, code, "No name " + diagnosticCode(word) + " is visible here.",
                        shared->second, "Write " + diagnosticCode("module:" + word) + " or import the declaration.");
                }
                else if (const auto hidden = module.privateSites.find(key); hidden != module.privateSites.end()) {
                    Diagnostic diagnostic{code, diagnosticCode(word) + " is private to each file that declares it.", at};
                    for (auto at : hidden->second) diagnostic.related.push_back({at, "Private declaration"});
                    if (!file.hasError(at)) result.diagnostics.push_back(std::move(diagnostic));
                }
                else error(at, code, "No name " + diagnosticCode(word) + " is visible here.");
            }
        }

        template<typename Path>
        inline void path(const Path& value) {
            const auto firstUse = result.uses.size();
            const auto writtenName = value.segment.name ? interner.text(value.segment.name->symbol) : std::string_view{};
            const auto priorRoot = directModuleRoot;
            if (writtenName != "type" && writtenName != "enum")
                std::visit([&](auto id) { directModuleRoot = id; }, value.base);
            walkPackOperand(value.base, true);
            directModuleRoot = priorRoot;
            if (value.segment.name) {
                NameTarget target{NameStatus::Deferred, "type-dependent"};
                if (const auto prior = entry(value.base)) {
                    auto& base = result.uses[*prior];
                    if (base.target.status == NameStatus::None) {
                        missingRoot(base.range, *base.name, "resolve.path-start");
                        base.target.status = NameStatus::Error;
                        target = {NameStatus::Error};
                    }
                    else if (base.target.kind == "reflection-namespace" && base.name) {
                        const auto space = reflectionSpace(interner.text(*base.name));
                        const auto* item = reflectionItem(*space, interner.text(value.segment.name->symbol));
                        if (item) {
                            target = {NameStatus::Deferred, item->kind == ReflectionKind::Pack ? "reflection-pack" : "reflection"};
                            target.reflection = item;
                        } else {
                            error(value.segment.name->at.source, "resolve.reflection-item", "The reflection namespace has no item named "
                                + diagnosticCode(spelling(value.segment.name->symbol)) + ".");
                            target = {NameStatus::Error};
                        }
                    }
                    else {
                        const bool groupedVariant = base.target.kind == "variant" && std::visit([&](auto id) {
                            if constexpr (std::is_same_v<decltype(id), ExprID>)
                                return std::holds_alternative<GroupExpr>(file.ast.exprs[id.index].syntax);
                            else return std::holds_alternative<GroupType>(file.ast.types[id.index].syntax);
                        }, value.base);
                        if (!groupedVariant) {
                            target = follow(base.target, *value.segment.name);
                            if (target.status == NameStatus::Error && isImportedModule(base.target) && base.name) {
                                const auto variable = lookup(*base.name);
                                if (variable.binding && sharesModuleName(variable.kind))
                                    result.modulePathAlternatives.try_emplace(value.segment.name->at.source,
                                        ModulePathAlternative{*base.name, *variable.binding, value.segment.name->symbol});
                            }
                        }
                    }
                    if (target.kind == "reflection-pack") {
                        for (std::size_t i = firstUse; i < result.uses.size(); ++i) {
                            const auto dependency = result.uses[i].expansion;
                            if (dependency && std::ranges::any_of(expansions, [&](const Boundary& frame) { return frame.range == *dependency; }))
                                reflectionDependencies[result.uses.size()].push_back(*dependency);
                        }
                    }
                }
                if (reflectionSpace(interner.text(value.segment.name->symbol)) && target.status != NameStatus::Error) {
                    const auto prior = entry(value.base);
                    const auto barePack = prior && (result.uses[*prior].target.kind == "pack"
                        || result.uses[*prior].target.kind == "reflection-pack") && !result.uses[*prior].expansion;
                    if (!barePack) target = {NameStatus::Deferred, "reflection-namespace"};
                }
                primary(*value.segment.name, target);
            }
            if (value.segment.operation) deferredOperation(value.segment.operation->nameSource(), "operator");
            walk(value.segment.arguments);
            walk(value.segment.operation);
        }
        inline void walk(const PathExpr& expr) { path(expr); }
        inline void walk(const PathType& type) { path(type); }

        inline void walk(const MemberExpr& expr) {
            walk(expr.operand);
            if (expr.member.name) primary(*expr.member.name, {NameStatus::Deferred, "member"});
            if (expr.member.operation) deferredOperation(expr.member.operation->nameSource(), "operator");
            walk(expr.member.arguments);
            walk(expr.member.operation);
            walk(expr.handle);
            if (expr.handle) deferredOperation(file.ast.exprs[expr.handle->index].source, "member-handle");
        }

        inline void walk(const IndexExpr& expr) {
            walkPackOperand(expr.operand, true);
            walk(expr.index);
            if (const auto base = entry(expr.operand); base && result.uses[*base].target.kind == "pack" && !result.uses[*base].expansion) {
                deferredOperation(file.ast.exprs[std::get<ExprID>(owner).index].source, "pack-element");
            }
        }

        inline void walk(const ArrayType& type) {
            walkPackOperand(type.element, true);
            walk(type.length);
            walk(type.lengthParameter);
        }

        inline void walk(const ImplementationParameterType& type) { walk(type.parameter); }

        inline void walk(const SliceType& type) { walkPackOperand(type.element, true); }

        template<typename Action>
        inline void expanding(SourceRange range, const std::optional<SpelledName>& label, Action action) {
            expansions.push_back({range, label});
            labeled(label, "expansion-label", action);
            expansions.pop_back();
            if (!result.expansionUses.contains(range.begin))
                error(range, "resolve.pack-expansion", "This expansion must select at least one pack element.");
        }

        inline void walk(const ExpansionStmt& stmt) {
            expanding(file.ast.stmts[std::get<StmtID>(owner).index].source, stmt.label, [&] { walk(stmt.pattern); });
        }

        inline void walk(const FoldExpr& fold) {
            expanding(file.ast.exprs[std::get<ExprID>(owner).index].source, fold.label, [&] { walk(fold.operand); });
        }

        inline void walk(const TraitFoldType& fold) {
            expanding(file.ast.types[std::get<TypeID>(owner).index].source, fold.label, [&] { walk(fold.operand); });
        }

        inline void walk(const InitializerItem& item) {
            if (item.field) {
                record(*item.field, {NameStatus::Deferred, "field"});
                if (!item.value && !item.useDefault && item.errors.empty())
                    result.shorthandFields.emplace(item.field->at.source.begin, record(*item.field, lookup(item.field->symbol)));
            }
            const auto values = [&] { walk(item.fieldHandle); walk(item.value); };
            if (item.expansion) expanding(item.at.source, item.expansionLabel, values);
            else values();
            walk(item.repeat);
        }

        inline void walk(const Argument& arg) {
            if (arg.name) record(*arg.name, {NameStatus::Deferred, "named-argument"});
            if (arg.expansion) expanding(arg.at.source, arg.expansionLabel, [&] { walk(arg.value); });
            else walk(arg.value);
        }

        inline void walk(const CallExpr& call) {
            auto callee = call.callee;
            while (const auto* group = std::get_if<GroupExpr>(&file.ast.exprs[callee.index].syntax)) callee = group->expression;
            const auto* name = std::get_if<NameExpr>(&file.ast.exprs[callee.index].syntax);
            const auto* directive = name && name->compiler && name->name ? compilerIdentifier(interner.text(name->name->symbol)) : nullptr;
            walk(call.callee);
            if (!directive || !compilerDiagnostic(directive->arguments)) return walk(call.arguments);
            bool condition = directive->arguments == CompilerArguments::ConditionAndMessage;
            for (const auto& arg : call.arguments.items) {
                const auto before = result.diagnostics.size();
                walk(arg);
                if (!std::exchange(condition, false) && arg.value && result.diagnostics.size() > before) {
                    auto& deferred = result.compilerMessageDiagnostics[arg.value->index];
                    deferred.append_range(result.diagnostics | std::views::drop(before));
                    result.diagnostics.resize(before);
                }
            }
        }
        inline void walk(const ComptimeArgument& arg) {
            if (arg.name) record(*arg.name, {NameStatus::Deferred, "named-argument"});
            if (arg.expansion) expanding(arg.at.source, arg.expansionLabel, [&] { walk(arg.value); });
            else walk(arg.value);
        }

        inline void walk(const ComptimeParameter& param) {
            walk(param.constraint);
            walk(param.defaults);
            if (param.pack && param.name) comptimePacks.insert(param.name->at.source);
            bind(param.name, param.pack ? "pack" : "comptime-parameter");
        }

        inline void walk(const ComptimeParameterList& parameters) {
            for (std::size_t i = 0; i < parameters.items.size(); ++i) {
                const auto& parameter = parameters.items[i];
                const auto firstUse = result.uses.size();
                walk(parameter);
                if (parameter.defaults.empty()) continue;
                const auto pending = parameters.items | std::views::drop(i);
                for (auto& use : result.uses | std::views::drop(firstUse)) {
                    if (!use.name || use.target.status != NameStatus::None
                        || std::ranges::none_of(parameter.defaults, [&](const TypeOrExpr& value) {
                            const auto at = std::visit([&](auto id) {
                                if constexpr (std::is_same_v<decltype(id), TypeID>) return file.ast.types[id.index].source;
                                else return file.ast.exprs[id.index].source;
                            }, value);
                            return at.begin <= use.range.begin && use.range.end <= at.end;
                        })) continue;
                    const auto found = std::ranges::find_if(pending, [&](const auto& item) {
                        return item.name && item.name->symbol == *use.name;
                    });
                    if (found == pending.end()) continue;
                    error(use.range, "resolve.comptime-default-scope", "A compile-time default can only reference earlier parameters.", found->name->at.source);
                    use.target = {NameStatus::Error};
                }
            }
        }
        inline void parameter(const Parameter& param, bool callable) {
            if (param.expansion) expanding(param.at.source, param.expansionLabel, [&] { walk(param.type); });
            else if (param.pack && param.type && !bareRuntimePackName(file.ast, interner, *param.type)) {
                expansions.push_back({param.at.source, {}});
                walk(param.type);
                expansions.pop_back();
            } else walk(param.type);
            walk(param.defaults);
            bind(param.name, param.receiver ? "receiver" : param.pack ? "pack" : "parameter", {}, false,
                param.transfer, callable ? "runtime-parameter" : "signature-parameter");
        }
        inline void walk(const Parameter& param) { parameter(param, false); }

        inline void checkOwnedContracts(const FunctionDecl& fn) {
            if (!fn.contracts) return;
            for (const auto& contract : fn.contracts->items) {
                if (contract.path.size() >= 2 && contract.namesTransferredParameter(fn.parameters))
                    error(contract.at.source, "own.contract-owned",
                        "The function already owns this parameter, so a partial void contract can't name its fields.");
            }
        }

        template<typename Fn>
        inline void callable(const Fn& fn) {
            nested([&] {
                for (const auto& param : fn.parameters.items)
                    if (param.receiver) bind(param.name, "receiver");
                walk(fn.comptimeParameters);
                walk(fn.result);
                if constexpr (requires { fn.operation; }) walk(fn.operation);
                if (fn.condition) nested([&] {
                    // A reference to a runtime parameter makes the condition non-constant.
                    // Leave bindings already visible to the condition available as usual.
                    for (const auto& param : fn.parameters.items) {
                        if (!param.name) continue;
                        const auto previous = lookup(param.name->symbol);
                        if (previous.status == NameStatus::None || (!param.pack && isImportedModule(previous)))
                            locals.back().emplace(param.name->symbol, NameTarget{NameStatus::Deferred, "parameter", {}, param.name->at.source});
                    }
                    walk(fn.condition);
                });
                for (const auto& param : fn.parameters.items)
                    if (!param.receiver) parameter(param, true);
                if constexpr (requires { fn.contracts; }) {
                    checkOwnedContracts(fn);
                    walk(fn.contracts);
                }
                walk(fn.body);
            });
        }
        inline void walk(const FunctionDecl& fn) {
            if (locals.size() == 1 && scope.module.index == 0 && fn.name && interner.text(fn.name->symbol) == "main") {
                if (!fn.parameters.items.empty()) error(fn.parameters.at.source, "resolve.entry-parameters", "The entry point `main` takes no parameters.");
                const auto& type = file.ast.types[fn.result.index];
                const auto* named = std::get_if<NamedType>(&type.syntax);
                const auto* builtin = std::get_if<BuiltinType>(&type.syntax);
                const bool wrongPrimitive = named
                    && named->name
                    && detail::isPrimitiveTypeName(interner.text(named->name->symbol))
                    && interner.text(named->name->symbol) != "i32";
                if ((builtin && interner.text(builtin->spelling) != "i32") || wrongPrimitive) error(type.source, "resolve.entry-result", "The entry point must return `i32`.");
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
                        target = first ? lookupPathRoot(part.name->symbol) : follow(target, *part.name);
                        if (target.status == NameStatus::None) {
                            missingRoot(part.name->at.source, part.name->symbol, "resolve.trait-name");
                            target = {NameStatus::Error};
                        }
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
                }, item.at.source);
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
                if (const auto* alias = std::get_if<AliasDecl>(&syntax))
                    bind(alias->name, "alias", DeclarationRef{file.ast.file, id});
            }
        }
        inline void walk(const DeclarationStmt& stmt) { localDeclaration(stmt.declaration); }
        inline void walk(const BlockStmt& block) { nested([&] { walk(block.hole); walk(block.statements); }); }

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
                const NameTarget target{NameStatus::Local, kind, {}, label->at.source};
                labels.back().emplace(label->symbol, target);
                if (kind == "expansion-label") record(*label, target);
            }
            action();
            labels.pop_back();
        }
        inline void jump(const std::optional<SpelledName>& label, bool loopOnly) {
            if (!label) return;
            for (auto it = labels.rbegin(); it != labels.rend(); ++it) {
                if (const auto dest = it->find(label->symbol); dest != it->end()) {
                    record(*label, dest->second);
                    if (dest->second.kind == "expansion-label")
                        error(label->at.source, "resolve.expansion-jump", "An expansion label cannot be a jump target.", dest->second.binding);
                    else if (loopOnly && dest->second.kind != "loop-label")
                        error(label->at.source, "resolve.continue-label", "A `continue` label must name a loop.", dest->second.binding);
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
                    nested([&] { bind(choice.head.name, "unwrap"); walk(choice.thenBranch); }, bodyRange(choice.thenBranch));
                    nested([&] { walk(choice.otherwise); });
                }
            );
        }
        inline void walk(const IfStmt& stmt) { branches(stmt); }
        inline void walk(const IfExpr& expr) { branches(expr); }
        inline void walk(const IteratorFor& head) {
            walk(head.type);
            if (const auto* postfix = std::get_if<PostfixExpr>(&file.ast.exprs[head.iterable.index].syntax);
                postfix && interner.text(postfix->operation) == "!") {
                const auto outer = std::exchange(owner, head.iterable);
                walkPackOperand(postfix->operand, true);
                owner = outer;
            } else walkPackOperand(head.iterable, true);
            std::optional<HandleKind> handle;
            if (const auto item = entry(head.iterable)) {
                const auto& use = result.uses[*item];
                if (use.target.reflection) handle = reflectionPackKind(use.target.reflection->name);
            }
            bind(head.name, head.category ? "comptime-parameter" : "loop-variable", {}, handle.has_value());
            if (head.name && handle) {
                const auto bound = lookup(head.name->symbol).binding;
                if (bound == head.name->at.source)
                    result.reflectionBindings.emplace(bound->begin, ReflectionBinding{*bound, file.ast.exprs[head.iterable.index].source, *handle});
            }
        }
        inline void walk(const ConditionHead& head) {
            walk(head.type);
            walk(head.condition);
            bind(head.name, "unwrap");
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
            while (const auto* group = std::get_if<GroupExpr>(&file.ast.exprs[expr.index].syntax)) expr = group->expression;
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
            std::vector<SourceRange> alternatives;
            bool first = true;
            for (const auto id : arm.patterns) {
                const auto* pattern = std::get_if<OperandPattern>(&file.ast.patterns[id.index].syntax);
                if (!pattern) continue;
                const auto* name = payload(pattern->expression);
                if (!name) walk(pattern->expression);
                if (first && name) binding = *name;
                if (!first && ((name != nullptr) != binding.has_value() || (name && name->symbol != binding->symbol)))
                    error(file.ast.patterns[id.index].source, "resolve.pattern-bindings", "Every alternative of an arm must bind the same names.");
                else if (recordBindings && !first && name) alternatives.push_back(name->at.source);
                first = false;
            }
            nested([&] { bind(binding, "match-payload"); walk(arm.body); }, bodyRange(arm.body));
            if (binding && !alternatives.empty()) result.equivalentBindings.try_emplace(binding->at.source, std::move(alternatives));
        }

        inline void walk(const LambdaExpr& expr) {
            for (const auto& capture : expr.captures.items) {
                walk(capture.type);
                walk(capture.initializer);
                if (!capture.initializer && capture.name && capture.errors.empty()) {
                    const auto target = lookup(capture.name->symbol);
                    record(*capture.name, target);
                    if (target.status == NameStatus::None)
                        error(capture.name->at.source, "resolve.capture", "No variable named " + diagnosticCode(spelling(capture.name->symbol)) + " is visible to capture.");
                }
            }
            walk(expr.result);
            for (const auto& param : expr.parameters.items) {
                walk(param.type);
                walk(param.defaults);
            }
            const auto outer = std::exchange(lambdaBoundary, locals.size());
            const auto outerLabels = labels;
            for (auto& scope : labels) std::erase_if(scope, [](const auto& entry) { return entry.second.kind != "expansion-label"; });
            const auto extent = bodyRange(expr.body);
            if (recordBindings) result.lambdaBodies.push_back(extent);
            nested([&] {
                for (const auto& capture : expr.captures.items) bind(capture.name, "capture");
                for (const auto& param : expr.parameters.items) bind(param.name, param.pack ? "pack" : "parameter");
                walk(expr.body);
            }, extent);
            lambdaBoundary = outer;
            labels = outerLabels;
        }
    };
} // namespace AOO::Frontend