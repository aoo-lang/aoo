#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "Declarations.hpp"
#include "HoverBuilder.hpp"
#include "Navigation.hpp"
#include "SourceLocations.hpp"

namespace AOO::LSP {
    struct NavigationBuilder {
        using Kind = SymbolKind;
        using Entry = Declarations::Entry;
        using Site = Declarations::Site;

        inline NavigationBuilder(const Declarations& declarations, SourceLocations& locations, const Boot::AnalysisSession::Syntax& syntax, bool markdown) :
            declarations(declarations),
            locations(locations),
            session(declarations.session),
            ast(session.index->files.at(syntax.source.id())->ast),
            names(session.resolved.at(ast.file)),
            result{syntax.source, markdown},
            hover(declarations, locations, result),
            expressions(ast.exprs.size()) {
            for (const auto& token : syntax.lexed.tokens) {
                if (token.kind == TokenKind::End) continue;
                const bool name = token.kind == TokenKind::Identifier || token.kind == TokenKind::CompilerIdentifier || token.kind == TokenKind::Label;
                result.tokens.push_back({token.range, name});
            }
        }

        inline Navigation build() && {
            types();
            for (auto it = declarations.sites.lower_bound({ast.file, 0}); it != declarations.sites.end() && it->first.first == ast.file; ++it) {
                const auto& entry = it->second;
                insert(entry.name, entry, bindings[entry.name.begin], true);
            }
            const auto& scope = session.graph.files.at(ast.file);
            aliases(scope.imports, scope.importSites);
            const auto& module = session.graph.modules[scope.module.index];
            aliases(module.names, module.nameSites);
            for (const auto& use : names.uses) reference(use);
            keywords();
            for (const auto& node : ast.stmts)
                if (const auto* unpack = std::get_if<DestructuringStmt>(&node.syntax)) destructuring(*unpack);
            for (std::size_t i = 0; i < expressions.size(); ++i) {
                const auto& syntax = ast.exprs[i].syntax;
                if (const auto* match = std::get_if<MatchExpr>(&syntax)) patterns(match->scrutinee, match->body);
                if (const auto* unwrap = std::get_if<UnwrapExpr>(&syntax); unwrap && unwrap->handler.match)
                    patterns(unwrap->operand, *unwrap->handler.match);
                const auto& checked = expressions[i];
                if (auto type = hover.spelling(checked.type); !type.empty()) {
                    // Only the final name denotes the value of a path or member.
                    // The enum tag intrinsic records its type on the call itself.
                    auto id = ExprID{i};
                    if (const auto* call = std::get_if<CallExpr>(&syntax); call && checked.builtin == "enum-tag") id = call->callee;
                    const auto& value = ast.exprs[id.index].syntax;
                    if (std::holds_alternative<PathExpr>(value) || std::holds_alternative<MemberExpr>(value)) {
                        const auto* use = declarations.primary(ast.file, id);
                        if (use && use->name && use->target.status != NameStatus::Error && !result.items.contains(use->range.begin))
                            result.expressions.emplace_back(use->range, type);
                    }
                    result.expressions.emplace_back(ast.exprs[i].source, std::move(type));
                }
                operation(i);
            }
            return std::move(result);
        }

    private:
        const Declarations& declarations;
        SourceLocations& locations;
        const Boot::AnalysisSession& session;
        const AST& ast;
        const FileNames& names;
        Navigation result;
        HoverBuilder hover;
        std::map<std::size_t, Entry> payloads;

        struct Target {
            std::optional<DeclarationRef> ref{};
            bool ambiguous = false;

            inline void record(std::optional<DeclarationRef> value) {
                if (!value || ambiguous) return;
                if (ref && ref != value) {
                    ambiguous = true;
                    ref.reset();
                }
                else ref = value;
            }
        };

        struct Expression {
            SemanticTypeID type{};
            SemanticTypeID trait{};
            Target target, requirement;
            std::string_view builtin{};
            const Entry* resolved = nullptr;
            Target condition, equality;
            ValueCategory category = ValueCategory::Unknown;
            std::vector<HoverBuilder::Call> calls, conditionCalls, equalityCalls;
            SemanticTypeID converted{};
        };

        std::vector<Expression> expressions;
        std::map<std::size_t, SemanticTypeID> bindings;
        std::map<std::size_t, ExprID> initializers;
        std::map<std::size_t, TypeOrExpr> constructors;

        // Navigation can only follow a common target. Hover keeps the individual
        // checked bindings and calls as well, including disagreeing instances.
        static inline void merge(SemanticTypeID& slot, SemanticTypeID value) {
            if (value.index <= TypeTable::inferred.index) return;
            if (slot == TypeTable::deferred) slot = value;
            else if (slot != value) slot = TypeTable::error;
        }

        inline void types() {
            auto bind = [&](const auto& entries) {
                for (const auto& entry : entries)
                    if (entry.site.file == ast.file) merge(bindings[entry.site.begin], entry.type);
            };
            auto record = [&](std::size_t i, const TypedExpression& value, const FunctionInstance* caller = nullptr) {
                auto& slot = expressions[i];
                merge(slot.type, value.type);
                merge(slot.converted, value.conversions.empty() ? value.type : value.conversions.back().target);
                slot.condition.record(value.condition);
                slot.equality.record(value.equalityOperator);
                if (value.category != ValueCategory::Unknown) slot.category = value.category;
                if (value.instance) slot.calls.push_back({&session.types.instances.at(*value.instance), caller});
                if (value.constantInstance) slot.calls.push_back({&session.types.instances.at(*value.constantInstance), caller});
                if (value.conditionInstance) slot.conditionCalls.push_back({&session.types.instances.at(*value.conditionInstance), caller});
                if (value.equalityInstance) slot.equalityCalls.push_back({&session.types.instances.at(*value.equalityInstance), caller});
                if (value.trait) merge(slot.trait, *value.trait);
                slot.target.record(value.target);
                slot.requirement.record(value.traitDeclaration);
                // The checker records unqualified variants on the match or
                // unwrap, not on the pattern's name expression.
                for (const auto& pattern : value.patterns) {
                    if (!pattern.variant) continue;
                    const auto& syntax = ast.patterns[pattern.pattern.index].syntax;
                    const auto* operand = std::get_if<OperandPattern>(&syntax);
                    if (!operand) continue;
                    auto id = operand->expression;
                    if (const auto* call = std::get_if<CallExpr>(&ast.exprs[id.index].syntax)) id = call->callee;
                    expressions[id.index].target.record(pattern.variant);
                    if (pattern.binding) merge(bindings[pattern.binding->begin], pattern.payload);
                }
                if (!value.builtin.empty()) slot.builtin = value.builtin;
            };
            const auto& file = session.types.files.at(ast.file);
            bind(file.declarations);
            for (std::size_t i = 0; i < file.expressions.size(); ++i) record(i, file.expressions[i]);
            for (const auto& instance : session.types.instances) {
                if (instance.source.file != ast.file) continue;
                bind(instance.declarations);
                for (const auto& [i, expr] : instance.expressions) record(i, expr, &instance);
            }
            for (const auto& node : ast.exprs) {
                if (const auto* match = std::get_if<MatchExpr>(&node.syntax)) payloadBindings(match->scrutinee, match->body);
                if (const auto* unwrap = std::get_if<UnwrapExpr>(&node.syntax); unwrap && unwrap->handler.match)
                    payloadBindings(unwrap->operand, *unwrap->handler.match);
            }
            initializerTypes();
        }

        inline void initializerTypes() {
            auto constructor = [&](ExprID id, TypeOrExpr type) {
                if (std::holds_alternative<InitializerExpr>(ast.exprs[id.index].syntax)) constructors.emplace(id.index, type);
            };
            // A bare initializer can get its type from a return even before
            // there is a checked instance. Assign nested lambda returns first.
            std::map<std::size_t, ExprID> returns;
            for (const auto& node : ast.stmts) {
                if (const auto* branch = std::get_if<IfStmt>(&node.syntax); branch && branch->head.name)
                    initializers.emplace(branch->head.name->at.source.begin, branch->head.condition);
                if (const auto* stmt = std::get_if<ReturnStmt>(&node.syntax); stmt && stmt->value)
                    returns.emplace(node.source.begin, *stmt->value);
                if (const auto* stmt = std::get_if<ExpressionBodyStmt>(&node.syntax)) returns.emplace(node.source.begin, stmt->expression);
            }
            auto body = [&](StmtID id, TypeID type) {
                const auto at = ast.stmts[id.index].source;
                auto it = returns.lower_bound(at.begin);
                while (it != returns.end() && it->first < at.end) {
                    constructor(it->second, type);
                    it = returns.erase(it);
                }
            };
            for (const auto& node : ast.exprs) {
                if (const auto* construct = std::get_if<ConstructionExpr>(&node.syntax))
                    constructor(construct->initializer, construct->constructor);
                if (const auto* branch = std::get_if<IfExpr>(&node.syntax); branch && branch->head.name)
                    initializers.emplace(branch->head.name->at.source.begin, branch->head.condition);
                if (const auto* lambda = std::get_if<LambdaExpr>(&node.syntax)) {
                    if (const auto* stmt = std::get_if<StmtID>(&lambda->body)) body(*stmt, lambda->result);
                    else constructor(std::get<ExprID>(lambda->body), lambda->result);
                }
            }
            for (const auto& node : ast.decls) {
                if (const auto* vars = std::get_if<VariableDecl>(&node.syntax)) {
                    for (const auto& var : vars->declarators) {
                        if (var.name) initializers.emplace(var.name->at.source.begin, var.initializer);
                        constructor(var.initializer, vars->type);
                    }
                }
                if (const auto* fn = std::get_if<FunctionDecl>(&node.syntax)) {
                    if (fn->body) body(*fn->body, fn->result);
                    if (fn->contracts) contracts(*fn);
                }
                if (const auto* op = std::get_if<OperatorDecl>(&node.syntax); op && op->body && op->result) body(*op->body, *op->result);
            }
        }

        inline void insert(SourceRange at, const Entry& entry, SemanticTypeID type, bool declaration = false, const std::vector<HoverBuilder::Call>& calls = {}) {
            if (at.begin >= at.end) return;
            Navigation::Item item{at, entry.kind, {}, declaration};
            const auto path = session.sources.file(entry.name.file).path();
            if (path != "<literal-code>" || locations.primary.starts_with("untitled:"))
                item.definition = locations.location(entry.name, true);
            if (!result.items.try_emplace(at.begin, std::move(item)).second) return;
            auto pattern = payloads.find(entry.name.begin);
            const auto& actual = entry.name.file == ast.file && pattern != payloads.end() ? pattern->second : entry;
            result.hovers.try_emplace(at.begin, hover.describe(at, actual, type, calls));
        }

        inline void builtin(SourceRange at, Kind kind, std::string description) {
            result.items.try_emplace(at.begin, Navigation::Item{at, kind, {}, false, true});
            result.hovers.try_emplace(at.begin, Navigation::Hover{at, std::move(description), {}});
        }

        inline void aliases(const SymbolTable<ModuleBinding>& targets, const SymbolTable<SourceRange>& sites) {
            for (const auto& [name, at] : sites) {
                if (at.file != ast.file || result.items.contains(at.begin) || session.graph.files.at(ast.file).uses.contains(at.begin)) continue;
                if (declarations.text(at) != session.names.text(name)) continue;
                const auto& binding = targets.at(name);
                if (const auto* entry = declarations.find(binding)) insert(at, *entry, {}, true);
                else if (const auto* keyword = std::get_if<CKeywordType>(&binding)) builtin(at, Kind::Type, std::string(keyword->primitive));
            }
        }

        inline const Entry* expressionTarget(DeclarationRef ref) const {
            const auto* variant = declarations.find(ref, true);
            return variant ? variant : declarations.find(ref);
        }

        inline const Entry* member(Site owner, Symbol name, bool trait = false) const {
            const auto& tables = trait ? declarations.traits : session.index->members;
            const auto table = tables.find(owner);
            if (table == tables.end()) return nullptr;
            const auto it = table->second.names.find(name);
            return it == table->second.names.end() ? nullptr : declarations.find(it->second);
        }

        inline const Entry* selfMember(SourceRange receiver, Symbol name) const {
            auto find = [&](const auto& tables, bool trait) -> const Entry* {
                for (const auto& [owner, table] : tables)
                    for (const auto& body : table.typeBodies)
                        if (body.file == receiver.file && body.begin <= receiver.begin && receiver.end <= body.end)
                            return member(owner, name, trait);
                return nullptr;
            };
            if (const auto* entry = find(declarations.traits, true)) return entry;
            return find(session.index->members, false);
        }

        // Resolve the declared receiver before looking at particular instances.
        // A constrained T and self in a default body name the trait's members.
        inline const Entry* declaredMember(FileID file, TypeOrExpr base, Symbol name, std::set<Site> aliases = {}) const {
            const auto& tree = session.index->files.at(file)->ast;
            if (const auto* type = std::get_if<TypeID>(&base)) {
                const auto& syntax = tree.types[type->index].syntax;
                if (const auto* qualifier = std::get_if<QualifierType>(&syntax)) return declaredMember(file, qualifier->type, name, std::move(aliases));
                if (const auto* group = std::get_if<GroupType>(&syntax)) return declaredMember(file, group->type, name, std::move(aliases));
                if (const auto* of = std::get_if<TypeOf>(&syntax)) return declaredMember(file, of->expression, name, std::move(aliases));
                if (const auto* combination = std::get_if<TraitCombinationType>(&syntax)) {
                    const auto* left = declaredMember(file, combination->left, name, aliases);
                    const auto* right = declaredMember(file, combination->right, name, std::move(aliases));
                    if (left && right && left != right) return nullptr;
                    return left ? left : right;
                }
            }
            const auto* use = declarations.primary(file, base);
            if (!use) return nullptr;
            const auto& target = use->target;
            if (target.kind == "receiver" && target.binding) return selfMember(*target.binding, name);
            if (target.kind == "comptime-parameter") {
                const auto* param = declarations.find(target);
                if (param && param->kind == Kind::TypeParameter && param->type)
                    return declaredMember(param->name.file, *param->type, name, std::move(aliases));
            }
            if (!target.identity) return nullptr;
            const auto* ref = std::get_if<DeclarationRef>(&*target.identity);
            if (!ref) return nullptr;
            const Site owner{ref->file, ref->declaration.index};
            const auto& decl = session.index->files.at(ref->file)->ast.decls[ref->declaration.index].syntax;
            if (const auto* alias = std::get_if<AliasDecl>(&decl)) {
                if (!aliases.insert(owner).second) return nullptr;
                return declaredMember(ref->file, alias->target, name, std::move(aliases));
            }
            return member(owner, name, std::holds_alternative<TraitDecl>(decl));
        }

        inline const Entry* receiverMember(ExprID base, Symbol name) const {
            for (;;) {
                const auto& syntax = ast.exprs[base.index].syntax;
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) {
                    base = group->expression;
                    continue;
                }
                if (const auto* op = std::get_if<PostfixExpr>(&syntax); op && session.names.text(op->operation) == "??") {
                    base = op->operand;
                    continue;
                }
                if (const auto* unwrap = std::get_if<UnwrapExpr>(&syntax)) {
                    base = unwrap->operand;
                    continue;
                }
                const auto* use = declarations.primary(ast.file, base);
                if (!use) return nullptr;
                if (use->target.kind == "receiver" && use->target.binding) return selfMember(*use->target.binding, name);
                const auto* entry = expressions[base.index].resolved;
                if (!entry || !entry->type) return nullptr;
                const auto file = entry->name.file;
                if (file != ast.file || declarations.text(ast.types[entry->type->index].source) != "auto")
                    return declaredMember(file, *entry->type, name);
                auto init = initializers.find(entry->name.begin);
                if (init == initializers.end() || init->second.index >= base.index) return nullptr;
                base = init->second;
            }
        }

        inline void payloadBindings(ExprID subject, const MatchBody& body) {
            while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[subject.index].syntax)) subject = group->expression;
            const auto& syntax = ast.exprs[subject.index].syntax;
            const auto* prefix = std::get_if<PrefixExpr>(&syntax);
            const auto* postfix = std::get_if<PostfixExpr>(&syntax);
            const bool mut = postfix && session.names.text(postfix->operation) == "!";
            const bool consume = !mut && ((prefix && session.names.text(prefix->operation) == "~") || expressions[subject.index].category == ValueCategory::Prvalue || std::holds_alternative<CallExpr>(syntax));
            for (const auto& arm : body.arms) {
                if (arm.patterns.empty()) continue;
                const auto* pattern = std::get_if<OperandPattern>(&ast.patterns[arm.patterns.front().index].syntax);
                if (!pattern) continue;
                const auto* call = std::get_if<CallExpr>(&ast.exprs[pattern->expression.index].syntax);
                if (!call || call->arguments.items.size() != 1 || !call->arguments.items.front().value) continue;
                const auto* value = std::get_if<NameExpr>(&ast.exprs[call->arguments.items.front().value->index].syntax);
                if (!value || !value->name) continue;
                const auto at = value->name->at.source;
                std::string label = consume ? "(local) auto " : mut ? "(view) auto! " :
                                                                      "(view) auto ";
                auto& entry = payloads.emplace(at.begin, Entry{at, Kind::Variable, label + declarations.text(at)}).first->second;
                entry.inferred = true;
            }
        }

        inline void patterns(ExprID subject, const MatchBody& body) {
            for (const auto& arm : body.arms) {
                const SpelledName* binding = nullptr;
                for (const auto id : arm.patterns) {
                    const auto* operand = std::get_if<OperandPattern>(&ast.patterns[id.index].syntax);
                    if (!operand) continue;
                    const auto* call = std::get_if<CallExpr>(&ast.exprs[operand->expression.index].syntax);
                    const auto callee = call ? call->callee : operand->expression;
                    const auto& checked = expressions[callee.index];
                    // Without a checked instance, only the declared type of
                    // the scrutinee can identify an unqualified variant.
                    const auto* variant = std::get_if<NameExpr>(&ast.exprs[callee.index].syntax);
                    if (variant && variant->name && !checked.resolved && !checked.target.ambiguous) {
                        const auto* entry = receiverMember(subject, variant->name->symbol);
                        if (entry && entry->kind == Kind::EnumMember) insert(variant->name->at.source, *entry, {});
                    }

                    // The resolver binds the first payload for the entire arm.
                    // Later alternatives spell that same binding again.
                    if (!call || call->arguments.items.size() != 1) continue;
                    const auto& arg = call->arguments.items.front();
                    if (!arg.value || arg.name || arg.expansion) continue;
                    const auto* payload = std::get_if<NameExpr>(&ast.exprs[arg.value->index].syntax);
                    if (!payload || !payload->name || payload->arguments) continue;
                    const auto& name = *payload->name;
                    if (id == arm.patterns.front()) binding = &name;
                    if (!binding || binding->symbol != name.symbol) continue;
                    const auto site = binding->at.source;
                    const Entry variable{site, Kind::Variable, declarations.text(site)};
                    insert(name.at.source, variable, bindings[site.begin], binding == &name);
                }
            }
        }

        inline const Entry* argument(const NameUse& use) const {
            const Entry* owner = nullptr;
            bool runtime = false;
            if (const auto* id = std::get_if<ExprID>(&use.node)) {
                const auto* call = std::get_if<CallExpr>(&ast.exprs[id->index].syntax);
                runtime = call != nullptr;
                const auto& callee = expressions[call ? call->callee.index : id->index];
                // An implementation may rename the parameters of its trait.
                if (callee.requirement.ambiguous) return nullptr;
                owner = callee.requirement.ref ? declarations.find(*callee.requirement.ref) : callee.resolved;
                if (!owner && expressions[id->index].target.ref) owner = declarations.find(*expressions[id->index].target.ref);
            }
            else if (const auto* id = std::get_if<TypeID>(&use.node)) {
                if (const auto* name = declarations.primary(ast.file, *id)) owner = declarations.find(name->target);
            }
            if (!owner) return nullptr;
            auto find = [&](const auto* list) -> const Entry* {
                if (list)
                    for (const auto& param : list->items)
                        if (param.name && param.name->symbol == use.name) return declarations.find(param.name->at.source);
                return nullptr;
            };
            return runtime ? find(owner->runtime) : find(owner->comptime);
        }

        inline void contracts(const FunctionDecl& fn) {
            for (const auto& item : fn.contracts->items) {
                if (item.path.empty()) continue;
                for (const auto& param : fn.parameters.items) {
                    if (!param.name || param.name->symbol != item.path.front().symbol) continue;
                    auto* entry = declarations.find(param.name->at.source);
                    for (std::size_t i = 1; entry && i < item.path.size(); ++i) {
                        const auto& field = item.path[i];
                        if (entry->type) entry = declaredMember(entry->name.file, *entry->type, field.symbol);
                        else if (i == 1 && param.receiver) entry = selfMember(entry->name, field.symbol);
                        else break;
                        if (entry) insert(field.at.source, *entry, {});
                    }
                    break;
                }
            }
        }

        inline void destructuring(const DestructuringStmt& unpack) {
            const auto type = expressions[unpack.initializer.index].type;
            const auto& shape = session.types.table[session.types.table.valueType(type)];
            for (const auto& slot : unpack.bindings) {
                const auto [local, field] = unpack.names(slot);
                if (!field || field == local) continue;
                const auto* entry = shape.declaration ?
                    member(*shape.declaration, field->symbol) :
                    receiverMember(unpack.initializer, field->symbol);
                if (entry) insert(field->at.source, *entry, bindings[local->at.source.begin]);
            }
        }

        inline void reference(const NameUse& use) {
            auto at = use.range;
            const auto& target = use.target;
            if (at.begin >= at.end || target.status == NameStatus::Error || target.kind == "literal") return;
            if (target.kind == "operator") {
                const auto token = std::ranges::lower_bound(result.tokens, at.begin, {}, &SourceRange::begin);
                if (token != result.tokens.begin()) {
                    const auto& prefix = *std::prev(token);
                    if (prefix.end == at.begin && declarations.text(prefix) == "op") at.begin = prefix.begin;
                }
            }
            const auto* entry = declarations.find(target);
            SemanticTypeID type;
            if (target.kind == "named-argument") entry = argument(use);
            else if (const auto* id = std::get_if<ExprID>(&use.node)) {
                auto& expr = expressions[id->index];
                const auto& syntax = ast.exprs[id->index].syntax;
                if (!entry && target.kind == "field" && use.name && std::holds_alternative<InitializerExpr>(syntax)) {
                    const auto& shape = session.types.table[session.types.table.valueType(expr.type)];
                    if (shape.declaration) entry = member(*shape.declaration, *use.name);
                    if (auto it = constructors.find(id->index); !entry && it != constructors.end()) entry = declaredMember(ast.file, it->second, *use.name);
                }
                else if (declarations.primary(ast.file, *id) == &use) {
                    type = expr.type;
                    const auto* access = std::get_if<MemberExpr>(&syntax);
                    if (access && use.name) entry = receiverMember(access->operand, *use.name);
                    if (!entry && expr.target.ref) entry = expressionTarget(*expr.target.ref);
                    if (!entry && use.name && access) {
                        const auto& trait = session.types.table[expr.trait];
                        if (trait.declaration) entry = member(*trait.declaration, *use.name, true);
                        if (!entry && !expr.builtin.empty()) {
                            const auto kind = expr.builtin == "ptr" || expr.builtin == "len" ? Kind::Method : Kind::Property;
                            builtin(at, kind, hover.spelling(type));
                            return;
                        }
                    }
                    if (!entry && use.name && !expr.target.ambiguous) {
                        if (const auto* path = std::get_if<PathExpr>(&syntax))
                            if (const auto* base = std::get_if<ExprID>(&path->base)) entry = receiverMember(*base, *use.name);
                    }
                    expr.resolved = entry;
                }
            }
            if (entry) {
                if (type == TypeTable::deferred && entry->name.file == ast.file) type = bindings[entry->name.begin];
                const auto* expr = std::get_if<ExprID>(&use.node);
                if (expr && declarations.primary(ast.file, *expr) == &use)
                    insert(at, *entry, type, false, expressions[expr->index].calls);
                else insert(at, *entry, type);
            }
            else if (target.status == NameStatus::Builtin && target.kind == "type") builtin(at, Kind::Type, declarations.text(at));
            else if (target.kind == "compiler") builtin(at, Kind::Macro, declarations.text(at));
            else if (target.identity) {
                if (const auto* keyword = std::get_if<CKeywordType>(&*target.identity))
                    builtin(at, Kind::Type, std::string(keyword->name) + " = " + std::string(keyword->primitive));
            }
        }

        inline std::optional<SourceRange> tokenAt(std::size_t start, std::size_t end, std::string_view word = {}) const {
            auto it = std::ranges::lower_bound(result.tokens, start, {}, &SourceRange::begin);
            for (; it != result.tokens.end() && it->end <= end; ++it)
                if (word.empty() || declarations.text(*it) == word) return *it;
            return {};
        }

        static inline void append(Navigation::Hover& value, const Navigation::Hover& part) {
            if (part.code.empty() || value.code == part.code) return;
            if (!value.code.empty()) value.code += '\n';
            value.code += part.code;
            if (!part.documentation.empty() && value.documentation != part.documentation) {
                if (!value.documentation.empty()) value.documentation += "\n\n";
                value.documentation += part.documentation;
            }
        }

        inline Navigation::Hover condition(SourceRange at, ExprID operand) const {
            const auto& expr = expressions[operand.index];
            if (expr.condition.ref) {
                if (const auto* entry = declarations.find(*expr.condition.ref))
                    return hover.describe(at, *entry, expr.type, expr.conditionCalls);
            }
            const auto& type = session.types.table[expr.type];
            if (type.name == "bool" || type.form == TypeForm::Nullable || type.form == TypeForm::TraitImplementation) {
                if (auto name = hover.spelling(expr.type); !name.empty())
                    return {at, "bool " + name + ":op if(self)", "Built-in operator."};
            }
            return {at};
        }

        inline void conditionKeyword(SourceRange source, ExprID operand, std::string_view keyword = "if") {
            auto token = tokenAt(source.begin, ast.exprs[operand.index].source.begin, keyword);
            if (!token) return;
            auto value = condition(*token, operand);
            if (!value.code.empty()) result.hovers.try_emplace(token->begin, std::move(value));
        }

        inline void keywords() {
            for (const auto& node : ast.stmts) {
                if (const auto* branch = std::get_if<IfStmt>(&node.syntax); branch && !branch->head.type)
                    conditionKeyword(node.source, branch->head.condition);
                if (const auto* loop = std::get_if<ForStmt>(&node.syntax); loop && loop->head)
                    if (const auto* head = std::get_if<CStyleFor>(&*loop->head)) conditionKeyword(node.source, head->condition, "for");
            }
            for (std::size_t i = 0; i < ast.decls.size(); ++i) {
                const auto& node = ast.decls[i];
                std::visit([&](const auto& decl) {
                    if constexpr (requires { decl.condition; })
                        if (decl.condition) conditionKeyword(decl.condition->at.source, decl.condition->expression);
                },
                    node.syntax);
                if (const auto* impl = std::get_if<TraitImplementationDecl>(&node.syntax)) {
                    auto token = tokenAt(node.source.begin, impl->body.at.source.begin, "trait");
                    if (!token) continue;
                    auto signature = declarations.text({ast.file, token->begin, impl->body.at.source.begin});
                    result.hovers.emplace(token->begin, Navigation::Hover{*token, llvm::StringRef(signature).rtrim().str(), hover.documentation(node.source)});
                }
                if (const auto* op = std::get_if<OperatorDecl>(&node.syntax); op && op->operation.spelling && session.names.text(*op->operation.spelling) == "if") {
                    const auto token = tokenAt(node.source.begin, op->parameters.at.source.begin, "if");
                    const auto* entry = declarations.find(DeclarationRef{ast.file, DeclID{i}});
                    if (token && entry) result.hovers.emplace(token->begin, hover.describe(*token, *entry, {}));
                }
            }
        }

        inline void operation(std::size_t i) {
            const auto& node = ast.exprs[i];
            const auto& checked = expressions[i];
            if (const auto* branch = std::get_if<IfExpr>(&node.syntax); branch && !branch->head.type)
                return conditionKeyword(node.source, branch->head.condition);
            if (checked.target.ambiguous || checked.builtin == "type-comparison") return;
            const auto* entry = checked.target.ref ? declarations.find(*checked.target.ref) : nullptr;
            if (entry && entry->kind != Kind::Operator) return;
            std::optional<ExprID> left, right;
            auto start = node.source.begin;
            const auto* prefix = std::get_if<PrefixExpr>(&node.syntax);
            const auto* assignment = std::get_if<AssignmentExpr>(&node.syntax);
            const auto* cast = std::get_if<ConversionExpr>(&node.syntax);
            const auto* index = std::get_if<IndexExpr>(&node.syntax);
            if (const auto* binary = std::get_if<BinaryExpr>(&node.syntax)) {
                left = binary->left;
                right = binary->right;
            }
            else if (assignment) {
                left = assignment->left;
                right = assignment->right;
            }
            else if (const auto* comparison = std::get_if<ComparisonExpr>(&node.syntax)) {
                const auto* lhs = std::get_if<ExprID>(&comparison->left);
                const auto* rhs = std::get_if<ExprID>(&comparison->right);
                if (!lhs || !rhs) return;
                left = *lhs;
                right = *rhs;
            }
            else if (const auto* postfix = std::get_if<PostfixExpr>(&node.syntax)) {
                const auto name = session.names.text(postfix->operation);
                if (name != "++" && name != "--") return;
                left = postfix->operand;
            }
            else if (index) left = index->operand;
            else if (cast) left = cast->operand;
            else if (prefix) left = prefix->operand;
            else return;
            if (!prefix) start = ast.exprs[left->index].source.end;
            const auto token = tokenAt(start, node.source.end);
            if (!token) return;
            auto op = declarations.text(*token);
            if (op == "in" || op == "dup" || op == "=" || op == ":=") return;
            if (assignment && op.ends_with('=')) op.pop_back();
            if (op == "!=") op = "==";
            const bool inclusive = op == ">=" || op == "<=";
            if (inclusive) op.pop_back();
            Navigation::Hover value{*token};
            if (entry) {
                // Compound assignment and condition keywords have no name use.
                // Keep the existing definition and token for other operators.
                if (!assignment) insert(*token, *entry, checked.type, false, checked.calls);
                value = hover.describe(*token, *entry, checked.type, checked.calls);
                if (checked.equality.ref) {
                    if (const auto* equality = declarations.find(*checked.equality.ref))
                        append(value, hover.describe(*token, *equality, {}, checked.equalityCalls));
                }
            }
            if (!entry || checked.builtin == "inclusive-comparison") {
                const auto& lhs = expressions[left->index];
                const auto owner = hover.spelling(lhs.converted);
                const auto other = right ? hover.spelling(expressions[right->index].converted) : std::string{};
                auto returns = hover.spelling(checked.type);
                if (owner.empty() || returns.empty() || (right && other.empty())) return;
                if (assignment) returns = owner;
                auto builtin = [&](std::string signature) {
                    append(value, {*token, std::move(signature), "Built-in operator."});
                };
                if (prefix && op == "!" && lhs.condition.ref) append(value, condition(*token, *left));
                else if (cast) builtin(owner + ":op " + returns + "(~self)");
                else if (index) {
                    if (index->slice) builtin(returns + " " + owner + ":op[..](self, usize..usize range)");
                    else builtin(returns + "* " + owner + ":op[](self, usize index)");
                }
                else if (right && (op == "&&" || op == "||")) {
                    for (auto operand : {*left, *right}) {
                        const auto& expr = expressions[operand.index];
                        if (session.types.table[expr.type].name == "bool") continue;
                        auto test = condition(*token, operand);
                        // The logical operator below supplies the built-in note once.
                        if (!expr.condition.ref) test.documentation.clear();
                        append(value, test);
                    }
                    builtin("bool bool:op" + op + "(self, bool other)");
                }
                else if (right) {
                    auto binary = [&](std::string_view name) {
                        builtin(returns + " " + owner + ":op" + std::string(name) + "(self, " + other + " other)");
                    };
                    if (!entry) binary(op);
                    if (inclusive) binary("==");
                }
                else if (op != "~" || returns == "void")
                    builtin(returns + " " + owner + ":op" + op + (op == "++" || op == "--" ? "(self!)" : "(self)"));
            }
            if (!value.code.empty()) result.hovers.insert_or_assign(token->begin, std::move(value));
        }
    };
} // namespace AOO::LSP