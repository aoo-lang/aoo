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
#include "ExpressionHovers.hpp"
#include "HoverBuilder.hpp"
#include "ImplicitHints.hpp"
#include "DocumentSyntax.hpp"
#include "Navigation.hpp"
#include "SourceLocations.hpp"

namespace AOO::LSP {
    struct NavigationBuilder {
        using Kind = SymbolKind;
        using Entry = Declarations::Entry;
        using Site = Declarations::Site;

        inline NavigationBuilder(const Declarations& declarations, SourceLocations& locations, const Boot::AnalysisSession::Syntax& syntax, bool markdown, unsigned pointerBits) :
            declarations(declarations),
            locations(locations),
            session(declarations.session),
            document(syntax),
            parsed(syntax.parsed),
            ast(session.index->files.at(syntax.source.id())->ast),
            names(session.resolved.at(ast.file)),
            result{syntax.source, markdown},
            hover(declarations, locations, result, pointerBits),
            expressions(ast.exprs.size()) {
            for (const auto& token : syntax.lexed.tokens) {
                if (token.kind == TokenKind::End) continue;
                const bool name = token.kind == TokenKind::Identifier || token.kind == TokenKind::CompilerIdentifier || token.kind == TokenKind::Label;
                result.tokens.push_back({token.range, name, token.kind});
            }
        }

        inline Navigation build() && {
            types();
            std::map<std::size_t, SourceRange> declarationOperatorHovers;
            for (std::size_t i = 0; i < ast.decls.size(); ++i) {
                if (const auto* op = std::get_if<OperatorDecl>(&ast.decls[i].syntax)) {
                    if (const auto* entry = declarations.find(DeclarationRef{ast.file, DeclID{i}})) {
                        const auto name = entry->name;
                        const SourceRange keyword{name.file, name.begin, name.begin + 2};
                        declarationOperatorHovers.emplace(name.begin, operatorHover(op->operation, keyword));
                    }
                }
            }
            for (auto it = declarations.sites.lower_bound({ast.file, 0}); it != declarations.sites.end() && it->first.first == ast.file; ++it) {
                const auto& entry = it->second;
                const auto hoverAt = declarationOperatorHovers.find(entry.name.begin);
                insert(entry.name, entry, bindings[entry.name.begin], true, {}, {},
                    hoverAt == declarationOperatorHovers.end() ? std::nullopt : std::optional{hoverAt->second});
                if (entry.kind == Kind::Method || entry.kind == Kind::Property)
                    referenceTarget(entry.name, entry.name);
            }
            const auto& importHovers = declarations.importHovers;
            for (auto it = importHovers.lower_bound({ast.file, 0}); it != importHovers.end() && it->first.first == ast.file; ++it)
                hover.visibleBindings.emplace(it->first.second, it->second);
            const auto& scope = session.graph.files.at(ast.file);
            aliases(scope.imports, scope.importSites);
            aliases(scope.names, scope.nameSites);
            for (const auto& use : names.uses) reference(use);
            details.sourceOperandTypes.resize(ast.exprs.size());
            // Initializers and arguments may point at names later in the file.
            for (const auto& [at, entry, type, ref] : pending) {
                const auto context = details.describe(*entry, ref);
                if (ref) result.hovers.try_emplace(at.begin, hover.describe(at, *entry, type, expressions[ref->index].calls, context));
                else result.hovers.try_emplace(at.begin, hover.describe(at, *entry, type, {}, context));
            }
            const auto highlightRoles = documentHighlightRoles();
            DocumentSyntax{document, result, highlightRoles, names}.build();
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
                            result.hovers.try_emplace(use->range.begin, Navigation::Hover{use->range, type});
                    }
                }
                operation(i);
            }
            syntaxColors();
            details.build();
            for (const auto& group : operatorHoverGroups) {
                const auto first = result.hovers.find(group.front().begin);
                if (first == result.hovers.end()) continue;
                for (std::size_t i = 1; i < group.size(); ++i) {
                    auto value = first->second;
                    value.range = group[i];
                    result.hovers.insert_or_assign(value.range.begin, std::move(value));
                }
            }
            ImplicitHints{details}.build();
            return std::move(result);
        }

    private:
        const Declarations& declarations;
        SourceLocations& locations;
        const Boot::AnalysisSession& session;
        const Boot::AnalysisSession::Syntax& document;
        const ParseResult& parsed;
        const AST& ast;
        const FileNames& names;
        Navigation result;
        HoverBuilder hover;
        ExpressionHovers details{hover, ast};
        std::map<std::size_t, Entry> payloads;
        std::vector<std::vector<SourceRange>> operatorHoverGroups;

        struct Target {
            std::optional<DeclarationRef> ref{};
            bool ambiguous = false;
            std::vector<DeclarationRef> definitions;

            inline void record(std::optional<DeclarationRef> value) {
                if (!value || ref == value) return;
                if (std::ranges::none_of(definitions, [&](const auto& old) { return old == *value; })) definitions.push_back(*value);
                if (ambiguous) return;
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
            Target target, requirement, definitionTarget;
            bool definitionError = false;
            std::string_view builtin{};
            const Entry* resolved = nullptr;
            Target condition, equality;
            bool comparisonReversed = false, equalityReversed = false;
            ValueCategory category = ValueCategory::Unknown;
            bool mutableClosure = false;
            std::vector<HoverBuilder::Call> calls, conditionCalls, equalityCalls;
            SemanticTypeID converted{};
        };

        std::vector<Expression> expressions;
        struct IterationFact {
            const TypedExpression* operand;
            SemanticTypeID iterator;
            bool pack;
        };
        struct IterationFacts {
            std::optional<IterationFact> file, declared;
            std::vector<std::pair<ExpressionHovers::Instance, IterationFact>> instances;
        };
        std::map<std::size_t, IterationFacts> iterations;
        std::map<std::size_t, SemanticTypeID> bindings;
        struct PendingHover {
            SourceRange at;
            const Entry* entry;
            SemanticTypeID type;
            std::optional<ExprID> reference;
        };
        std::vector<PendingHover> pending;
        std::map<std::size_t, TypeOrExpr> constructors;
        std::set<std::size_t> potentialVoidMarkers;

        // Navigation can only follow a common target. Hover keeps the individual
        // checked bindings and calls as well, including disagreeing instances.
        static inline void merge(SemanticTypeID& slot, SemanticTypeID value) {
            if (value.index <= TypeTable::inferred.index) return;
            if (slot == TypeTable::deferred) slot = value;
            else if (slot != value) slot = TypeTable::error;
        }

        inline void recordIteration(ExprID operand, SemanticTypeID iterator, bool pack,
            ExpressionHovers::Instance caller, const TypedExpansion* frame, bool symbolic) {
            const TypedExpression* value = nullptr;
            if (frame) {
                if (const auto found = frame->expressions.find(operand.index); found != frame->expressions.end()) value = &found->second;
            }
            if (!value && caller) {
                if (const auto found = caller->expressions.find(operand.index); found != caller->expressions.end()) value = &found->second;
            }
            else if (!caller) value = &details.checked(operand, nullptr);
            if (!value && !pack) return;
            auto& site = iterations[operand.index];
            const IterationFact fact{value, iterator, pack};
            if (symbolic) site.declared = fact;
            else if (caller) site.instances.emplace_back(caller, fact);
            else site.file = fact;
        }

        inline void recordLoopIterations(const std::map<std::size_t, TypedStatement>& statements,
            ExpressionHovers::Instance caller = nullptr, const TypedExpansion* frame = nullptr, bool symbolic = false) {
            for (const auto& [i, statement] : statements) {
                const auto* loop = std::get_if<ForStmt>(&ast.stmts[i].syntax);
                if (!loop || !loop->head) continue;
                if (const auto* head = std::get_if<IteratorFor>(&*loop->head))
                    recordIteration(head->iterable, statement.iterator.value_or(TypeTable::deferred), statement.packIterations.has_value(), caller, frame, symbolic);
            }
        }

        inline void types() {
            auto bind = [&](const auto& entries) {
                for (const auto& entry : entries)
                    if (entry.site.file == ast.file) merge(bindings[entry.site.begin], entry.type);
            };
            auto record = [&](std::size_t i, const TypedExpression& value, const FunctionInstance* caller = nullptr, const TypedExpansion* frame = nullptr) {
                auto& slot = expressions[i];
                if (caller) details.instances[i].emplace_back(caller, &value);
                merge(slot.type, value.type);
                const auto& callable = session.types.table[session.types.table.valueType(value.type)];
                slot.mutableClosure |= callable.form == TypeForm::Closure
                    && std::ranges::any_of(callable.captures, [&](auto id) { return session.types.table[id].form == TypeForm::Mutable; });
                merge(slot.converted, value.conversions.empty() ? value.type : value.conversions.back().target);
                slot.condition.record(value.condition);
                slot.equality.record(value.equalityOperator);
                if (value.target) slot.comparisonReversed = value.comparisonReversed;
                if (value.equalityOperator) slot.equalityReversed = value.equalityReversed;
                if (const auto* iteration = std::get_if<IterationExpr>(&ast.exprs[i].syntax))
                    recordIteration(iteration->operand, value.type, false, caller, frame, false);
                if (value.category != ValueCategory::Unknown) slot.category = value.category;
                if (value.instance) slot.calls.push_back({&session.types.instances.at(*value.instance), caller, &value.comptimeSpelling});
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
            for (auto at : file.emptyExpansions) details.emptyExpansions[at].push_back(nullptr);
            bind(file.declarations);
            for (std::size_t i = 0; i < file.expressions.size(); ++i) record(i, file.expressions[i]);
            recordLoopIterations(file.statements);
            for (const auto& instance : session.types.instances) {
                if (instance.source.file != ast.file) continue;
                for (auto at : instance.emptyExpansions) details.emptyExpansions[at].push_back(&instance);
                bind(instance.declarations);
                for (const auto& [i, expr] : instance.expressions) record(i, expr, &instance);
                recordLoopIterations(instance.statements, &instance);
                for (const auto& [path, expansion] : instance.expansions) {
                    bind(expansion.declarations);
                    for (const auto& [i, expr] : expansion.expressions) record(i, expr, &instance, &expansion);
                    recordLoopIterations(expansion.statements, &instance, &expansion);
                    for (const auto& [at, type] : expansion.comptimeTypes) details.comptimeTypeExpansions[at].emplace_back(&instance, type);
                }
            }
            if (session.genericDefinitions) {
                const auto& definitions = *session.genericDefinitions;
                for (auto id : definitions.bodies) {
                    const auto& body = definitions.types.instances[id];
                    if (body.source.file != ast.file) continue;
                    recordLoopIterations(body.statements, &body, nullptr, true);
                    for (const auto& [i, value] : body.expressions) {
                        if (const auto* iteration = std::get_if<IterationExpr>(&ast.exprs[i].syntax))
                            recordIteration(iteration->operand, value.type, false, &body, nullptr, true);
                        details.definitionFacts[i] = &value;
                        if (value.type == TypeTable::error) expressions[i].definitionError = true;
                        else if (!value.provisionalIndex) expressions[i].definitionTarget.record(value.target);
                        if (!value.symbolicArguments.empty()) details.symbolicCalls[i] = &value.symbolicArguments;
                    }
                }
            }
            for (const auto& node : ast.exprs) {
                if (const auto* match = std::get_if<MatchExpr>(&node.syntax)) payloadBindings(match->scrutinee, match->body);
                if (const auto* unwrap = std::get_if<UnwrapExpr>(&node.syntax); unwrap && unwrap->handler.match)
                    payloadBindings(unwrap->operand, *unwrap->handler.match);
            }
            initializerTypes();
        }

        inline std::map<NodeID, CSTKind> documentHighlightRoles() const {
            using K = CSTKind;
            std::map<NodeID, CSTKind> roles;
            for (const auto& type : ast.types) {
                if (std::holds_alternative<ArrayType>(type.syntax)) roles[type.origin] = K::ArrayType;
                else if (std::holds_alternative<SliceType>(type.syntax)) roles[type.origin] = K::SliceType;
                else if (const auto* qual = std::get_if<QualifierType>(&type.syntax); qual && session.names.text(qual->qualifier) == "!")
                    roles[type.origin] = K::MutableType;
                else if (const auto* trait = std::get_if<TraitCombinationType>(&type.syntax))
                    roles[type.origin] = session.names.text(trait->operation) == "|" ? K::TraitUnion : K::TraitIntersection;
            }
            // The parser also represents void in Cell<void> and T == void as a literal.
            const auto typeLiterals = [&](const ProgramTypes& types) {
                if (auto file = types.files.find(ast.file); file != types.files.end())
                    for (auto i : file->second.typeLiterals) roles[ast.exprs[i].origin] = K::BuiltinType;
            };
            typeLiterals(session.types);
            if (session.genericDefinitions) typeLiterals(session.genericDefinitions->types);
            for (const auto& node : ast.exprs) {
                const auto* index = std::get_if<IndexExpr>(&node.syntax);
                if (index && !index->slice && typeOperand(index->operand, true) && !details.wholeTypePack(index->operand))
                    roles[node.origin] = K::ArrayType;
            }
            return roles;
        }

        inline void initializerTypes() {
            auto constructor = [&](ExprID id, TypeOrExpr type) {
                if (const auto* expected = std::get_if<TypeID>(&type)) details.expected.emplace(id.index, *expected);
                if (std::holds_alternative<InitializerExpr>(ast.exprs[id.index].syntax)) constructors.emplace(id.index, type);
            };
            // A bare initializer can get its type from a return even before
            // there is a checked instance. Assign nested lambda returns first.
            std::map<std::size_t, ExprID> returns;
            for (const auto& node : ast.stmts) {
                if (const auto* branch = std::get_if<IfStmt>(&node.syntax); branch && branch->head.name) {
                    details.initializers.emplace(branch->head.name->at.source.begin, branch->head.condition);
                    details.conditionalBindings.insert(branch->head.name->at.source.begin);
                }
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
                if (const auto* call = std::get_if<CallExpr>(&node.syntax)) {
                    details.calls.emplace(details.ungroup(call->callee).index, call);
                    for (const auto& arg : call->arguments.items)
                        if (arg.value) potentialVoidMarkers.insert(details.ungroup(*arg.value).index);
                }
                if (const auto* match = std::get_if<MatchExpr>(&node.syntax))
                    potentialVoidMarkers.insert(details.ungroup(match->scrutinee).index);
                if (const auto* construct = std::get_if<ConstructionExpr>(&node.syntax))
                    constructor(construct->initializer, construct->constructor);
                if (const auto* branch = std::get_if<IfExpr>(&node.syntax); branch && branch->head.name) {
                    details.initializers.emplace(branch->head.name->at.source.begin, branch->head.condition);
                    details.conditionalBindings.insert(branch->head.name->at.source.begin);
                }
                if (const auto* lambda = std::get_if<LambdaExpr>(&node.syntax)) {
                    if (const auto* stmt = std::get_if<StmtID>(&lambda->body)) body(*stmt, lambda->result);
                    else constructor(std::get<ExprID>(lambda->body), lambda->result);
                }
            }
            for (const auto& node : ast.decls) {
                if (const auto* vars = std::get_if<VariableDecl>(&node.syntax)) {
                    for (const auto& var : vars->declarators) {
                        if (var.name) details.initializers.emplace(var.name->at.source.begin, var.initializer);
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

        inline bool addItem(SourceRange at, const Entry& entry, bool declaration = false) {
            if (at.begin >= at.end) return false;
            Navigation::Item item{at, entry.kind};
            if (!declaration || entry.kind != Kind::Operator) {
                const auto path = session.sources.file(entry.name.file).path();
                if (path != "<literal-code>" || locations.primary.starts_with("untitled:"))
                    item.definition = locations.location(entry.name, true);
            }
            return result.items.try_emplace(at.begin, std::move(item)).second;
        }

        inline void addDefinitions(SourceRange at, Kind kind, const Target& target) {
            if (target.ref) {
                if (const auto* entry = expressionTarget(*target.ref)) addItem(at, *entry);
                return;
            }
            if (target.definitions.empty()) return;
            Navigation::Item item{at, kind};
            std::set<SourceRange> sites;
            for (auto ref : target.definitions)
                if (const auto* entry = expressionTarget(ref))
                    if (session.sources.file(entry->name.file).path() != "<literal-code>" || locations.primary.starts_with("untitled:"))
                        sites.insert(entry->name);
            for (auto site : sites) {
                auto location = locations.location(site, true);
                if (std::ranges::none_of(item.definitions, [&](const auto& existing) {
                    return existing.uri == location.uri && existing.range == location.range;
                })) item.definitions.push_back(std::move(location));
            }
            result.items.try_emplace(at.begin, std::move(item));
        }

        struct ObservedHover {
            HoverBuilder::Results rows;
            Target targets;
            std::optional<std::string> docs;
            std::optional<Kind> kind;
            bool sharedKind = true, modified = false, builtinOnly = true, hasBuiltin = false;

            inline void add(ExpressionHovers::Instance instance, std::string signature, std::string documentation,
                Kind category, std::optional<DeclarationRef> target = {}, bool mutableReceiver = false) {
                if (!docs) docs = std::move(documentation);
                else if (*docs != documentation) docs->clear();
                if (!kind) kind = category;
                else sharedKind &= *kind == category;
                modified |= mutableReceiver;
                builtinOnly &= !target;
                hasBuiltin |= !target;
                targets.record(target);
                rows.add({}, std::move(signature), instance);
            }
        };

        inline bool observed(SourceRange at, const ObservedHover& value, Kind fallback) {
            if (!value.kind) return false;
            addDefinitions(at, value.sharedKind ? *value.kind : fallback, value.targets);
            if (value.sharedKind) result.highlights.insert_or_assign(at.begin,
                Navigation::Highlight{at, *value.kind, false, value.modified, false, value.builtinOnly});
            else if (value.modified) {
                if (const auto found = result.highlights.find(at.begin); found != result.highlights.end()) found->second.modified = true;
            }
            auto text = hover.format(value.rows);
            if (!text.empty()) result.hovers.insert_or_assign(at.begin, Navigation::Hover{at, std::move(text), value.docs.value_or("")});
            return true;
        }

        inline bool observedMember(SourceRange at, ExprID id, const MemberExpr* access) {
            if (details.instances[id.index].empty()) return false;
            const auto& table = session.types.table;
            if (access) {
                auto declared = details.written(access->operand);
                if (access->dereference) declared = ExpressionHovers::pointee(std::move(declared));
                const auto name = declarations.text(at);
                if ((declared.ends_with("[]") && (name == "len" || name == "ptr"))
                    || (declared.contains("..") && (name == "start" || name == "end"))
                    || ((declared == "f32" || declared == "f64") && name == "toBits")) return false;
            }
            else if (const auto* path = std::get_if<PathExpr>(&ast.exprs[id.index].syntax)) {
                const auto base = declarations.text(source(path->base));
                if (base == "f32" || base == "f64") return false;
            }
            ObservedHover candidates;
            for (const auto& [instance, value] : details.instances[id.index]) {
                if (value->type == TypeTable::error) continue;
                if (const auto* entry = value->target ? expressionTarget(*value->target) : nullptr) {
                    const bool modified = entry->runtime && !entry->runtime->items.empty() && entry->runtime->items.front().mutableReceiver;
                    candidates.add(instance, entry->exported + entry->signature, hover.documentation(entry->documentation.value_or(entry->name)),
                        entry->kind, value->target, modified);
                    continue;
                }
                const auto name = value->builtin;
                const bool method = name == "len" || name == "ptr" || name == "fromBits" || name == "toBits";
                if (!method && name != "inf" && name != "nan" && name != "start" && name != "end") continue;
                const auto& type = table[value->type];
                if (method && type.parts.empty()) continue;
                const auto returns = hover.spelling(method ? type.parts.front() : value->type);
                std::string owner;
                if (access) {
                    auto id = table.valueType(details.checked(access->operand, instance).type);
                    if (access->dereference && table[id].form == TypeForm::Pointer) id = table.valueType(table[id].parts.front());
                    owner = hover.spelling(id);
                }
                else if (name == "fromBits" || !method) owner = returns;
                else if (name == "toBits" && type.parts.size() > 1) owner = hover.spelling(type.parts.back());
                if (owner.empty() || returns.empty()) continue;
                auto signature = (method ? "" : "(field) ") + returns + " " + owner + ":" + std::string(name);
                if (method) signature += name == "fromBits" ? "(" + hover.spelling(type.parts.back()) + " bits)" : "(self)";
                candidates.add(instance, std::move(signature), method ? "Built-in method." : "Built-in field.", method ? Kind::Method : Kind::Property);
            }
            if (const auto alias = details.memberAlias(id)) hover.addAlias(candidates.rows, *alias);
            if (!observed(at, candidates, Kind::Property)) return false;
            if (candidates.builtinOnly || candidates.hasBuiltin)
                result.referenceSites.try_emplace(at.begin, Navigation::ReferenceSite{at, {}});
            else for (auto ref : candidates.targets.definitions)
                if (const auto* entry = expressionTarget(ref)) referenceTarget(at, entry->name);
            details.instanceMembers.insert(id.index);
            return true;
        }

        inline void referenceTarget(SourceRange at, SourceRange target, bool topLevel = false) {
            auto& references = result.referencesByDefinition[target];
            if (target.file == ast.file) {
                references.insert(target);
                result.referenceSites.try_emplace(target.begin, Navigation::ReferenceSite{target, {target}, topLevel});
            }
            references.insert(at);
            auto& site = result.referenceSites.try_emplace(at.begin, Navigation::ReferenceSite{at, {}, topLevel}).first->second;
            if (std::ranges::none_of(site.targets, [&](SourceRange declared) { return declared == target; }))
                site.targets.push_back(target);
        }

        inline void insert(SourceRange at, const Entry& entry, SemanticTypeID type, bool declaration = false, const std::vector<HoverBuilder::Call>& calls = {},
            std::optional<ExprID> ref = {}, std::optional<SourceRange> hoverAt = {}) {
            if (!addItem(at, entry, declaration)) return;
            if (entry.topLevel) referenceTarget(at, entry.name, true);
            else result.referenceBindings.try_emplace(at.begin, Navigation::ReferenceSite{at, {entry.name}});
            auto pattern = payloads.find(entry.name.begin);
            const auto& actual = entry.name.file == ast.file && pattern != payloads.end() ? pattern->second : entry;
            result.highlights.emplace(at.begin, Navigation::Highlight{at, actual.kind, actual.view, false, declaration});
            const auto hoverRange = hoverAt.value_or(at);
            if (ref || (declaration && actual.type && actual.name.file == ast.file && details.initializers.contains(actual.name.begin)))
                pending.push_back({hoverRange, &actual, type, ref});
            else result.hovers.try_emplace(hoverRange.begin, hover.describe(hoverRange, actual, type, calls));
        }

        inline void builtin(SourceRange at, Kind kind, std::string code, std::string documentation = {}) {
            result.items.try_emplace(at.begin, Navigation::Item{at, kind});
            result.highlights.try_emplace(at.begin, Navigation::Highlight{at, kind, false, false, false, true});
            result.hovers.try_emplace(at.begin, Navigation::Hover{at, std::move(code), std::move(documentation)});
        }

        inline void aliases(const SymbolTable<ModuleBinding>& targets, const SymbolTable<SourceRange>& sites) {
            for (const auto& [name, at] : sites) {
                if (at.file != ast.file || result.items.contains(at.begin) || session.graph.files.at(ast.file).uses.contains(at.begin)) continue;
                if (declarations.text(at) != session.names.text(name)) continue;
                const auto& binding = targets.at(name);
                if (const auto* entry = declarations.find(binding)) insert(at, *entry, {}, true);
                else if (const auto* keyword = std::get_if<CKeywordType>(&binding)) cType(at, *keyword);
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
                if (const auto* query = std::get_if<TraitQueryExpr>(&syntax))
                    return declaredMember(ast.file, query->trait, name);
                const auto* use = declarations.primary(ast.file, base);
                if (!use) return nullptr;
                if (use->target.kind == "receiver" && use->target.binding) return selfMember(*use->target.binding, name);
                const auto* entry = expressions[base.index].resolved;
                if (!entry) entry = declarations.find(use->target);
                if (!entry || !entry->type) return nullptr;
                const auto file = entry->name.file;
                if (file != ast.file || declarations.text(ast.types[entry->type->index].source) != "auto")
                    return declaredMember(file, *entry->type, name);
                auto init = details.initializers.find(entry->name.begin);
                if (init == details.initializers.end() || init->second.index >= base.index) return nullptr;
                base = init->second;
            }
        }

        // A partially written call may have no checked receiver yet.
        inline const Entry* declaredTraitPath(const PathExpr& path) const {
            auto file = ast.file;
            auto base = path.base;
            std::set<Site> aliases;
            for (;;) {
                const auto& tree = session.index->files.at(file)->ast;
                if (const auto* expr = std::get_if<ExprID>(&base)) {
                    const auto& syntax = tree.exprs[expr->index].syntax;
                    if (const auto* group = std::get_if<GroupExpr>(&syntax)) { base = group->expression; continue; }
                    if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) { base = wrapped->type; continue; }
                }
                else if (const auto* group = std::get_if<GroupType>(&tree.types[std::get<TypeID>(base).index].syntax)) {
                    base = group->type;
                    continue;
                }
                const auto* use = declarations.primary(file, base);
                if (!use || !use->target.identity) return nullptr;
                const auto* ref = std::get_if<DeclarationRef>(&*use->target.identity);
                if (!ref) return nullptr;
                const Site site{ref->file, ref->declaration.index};
                const auto& target = session.index->files.at(ref->file)->ast;
                const auto& syntax = target.decls[ref->declaration.index].syntax;
                if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                    if (!alias->trait || !aliases.insert(site).second) return nullptr;
                    file = ref->file;
                    base = alias->target;
                    continue;
                }
                if (!std::holds_alternative<TraitDecl>(syntax)) return nullptr;
                if (path.segment.name) {
                    const auto* entry = member(site, path.segment.name->symbol, true);
                    return entry && entry->kind == Kind::Method ? entry : nullptr;
                }
                if (!path.segment.operation || !path.segment.operation->spelling) return nullptr;
                const Entry* entry = nullptr;
                const auto found = declarations.traits.find(site);
                if (found == declarations.traits.end()) return nullptr;
                for (auto candidate : found->second.operators) {
                    const auto& op = std::get<OperatorDecl>(target.decls[candidate.declaration.index].syntax);
                    if (op.operation.spelling != path.segment.operation->spelling) continue;
                    if (entry) return nullptr;
                    entry = declarations.find(candidate);
                }
                return entry;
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
                auto& entry = payloads.emplace(at.begin, Entry{at, mut ? Kind::Mutable : Kind::Constant, label + declarations.text(at)}).first->second;
                entry.inferred = true;
                entry.view = !consume;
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
                    const Entry variable{site, Kind::Constant, declarations.text(site)};
                    insert(name.at.source, variable, bindings[site.begin], binding == &name);
                }
            }
        }

        inline const Entry* argument(const NameUse& use) {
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
                        if (param.name && param.name->symbol == use.name) {
                            if (runtime) hover.namedParameters.emplace(use.range.begin, param.at.source);
                            return declarations.find(param.name->at.source);
                        }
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
            if (target.kind == "current-module") {
                const auto* entry = declarations.find(target);
                const auto label = entry ? entry->signature : "module <root>";
                result.highlights.try_emplace(at.begin, Navigation::Highlight{at, Kind::Keyword});
                result.hovers.try_emplace(at.begin, Navigation::Hover{at, label, {}});
                return;
            }
            std::optional<SourceRange> operatorPrefix;
            std::optional<SourceRange> operatorKeyword;
            if (target.kind == "operator") {
                const auto token = std::ranges::lower_bound(result.tokens, at.begin, {}, &SourceRange::begin);
                if (token != result.tokens.begin()) {
                    const auto& prefix = *std::prev(token);
                    if (declarations.text(prefix) == "op") {
                        operatorKeyword = prefix;
                        const auto gap = result.source.bytes().substr(prefix.end, at.begin - prefix.end);
                        if (gap.find_first_not_of(" \t") == std::string_view::npos) at.begin = prefix.begin;
                        else operatorPrefix = prefix;
                    }
                }
            }
            if (target.binding) {
                const auto site = *target.binding;
                const auto binding = declarations.importSites.find({site.file, site.begin});
                if (binding != declarations.importSites.end()) hover.visibleBindings.try_emplace(at.begin, binding->second);
                else if (target.status == NameStatus::Import)
                    hover.visibleBindings.try_emplace(at.begin, HoverBuilder::Binding{false, declarations.text(at)});
            }
            const auto* entry = declarations.find(target);
            if (entry) if (const auto* id = std::get_if<ExprID>(&use.node)) {
                if (const auto* lambda = std::get_if<LambdaExpr>(&ast.exprs[id->index].syntax);
                    lambda && std::ranges::any_of(lambda->captures.items, [&](const auto& capture) {
                        return !capture.initializer && capture.name && capture.name->at.source.begin == at.begin;
                    })) {
                    if (auto item = result.items.find(at.begin); item != result.items.end())
                        item->second.definition = locations.location(entry->name, true);
                    return;
                }
            }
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
                    if (access && use.name) {
                        if (expr.definitionTarget.ref) entry = expressionTarget(*expr.definitionTarget.ref);
                        if (!entry && details.instances[id->index].empty() && expr.target.ref
                            && std::holds_alternative<TraitQueryExpr>(ast.exprs[details.ungroup(access->operand).index].syntax))
                            entry = expressionTarget(*expr.target.ref);
                        if (!entry && !expr.definitionTarget.ambiguous && !expr.definitionError)
                            entry = receiverMember(access->operand, *use.name);
                    }
                    if (!entry && !access) if (const auto* path = std::get_if<PathExpr>(&syntax)) {
                        if (expr.definitionTarget.ref) entry = expressionTarget(*expr.definitionTarget.ref);
                        if (const auto* requirement = declaredTraitPath(*path); requirement && use.name) {
                            const auto call = details.calls.find(id->index);
                            if (call != details.calls.end() && !call->second->arguments.items.empty()) {
                                const auto receiver = call->second->arguments.items.front().value;
                                if (receiver && receiverMember(*receiver, *use.name) == requirement) entry = requirement;
                            }
                        }
                    }
                    if (!entry && !expr.definitionError && (access || std::holds_alternative<PathExpr>(syntax)) && observedMember(at, *id, access)) return;
                    if (!entry && expr.target.ref && !(access && expr.definitionError)) {
                        entry = expressionTarget(*expr.target.ref);
                        if (access && use.name && entry && !details.instances[id->index].empty() && receiverMember(details.origin(access->operand), *use.name) != entry)
                            details.instanceMembers.insert(id->index);
                    }
                    if (!entry && (expr.builtin == "fromBits" || expr.builtin == "toBits" || expr.builtin == "inf" || expr.builtin == "nan")) {
                        const bool method = expr.builtin == "fromBits" || expr.builtin == "toBits";
                        const auto& parts = session.types.table[type].parts;
                        if (method && !parts.empty()) {
                            const auto owner = expr.builtin == "fromBits" ? hover.spelling(parts.front()) :
                                session.types.table[parts.front()].name == "u32" ? "f32" : "f64";
                            const auto signature = hover.spelling(parts.front()) + " " + owner + ":" + std::string(expr.builtin)
                                + (expr.builtin == "fromBits" ? "(" + hover.spelling(parts.back()) + " bits)" : "(self)");
                            builtin(at, Kind::Method, signature);
                        }
                        else if (!method) builtin(at, Kind::Property, hover.spelling(type) + " " + hover.spelling(type) + ":" + std::string(expr.builtin));
                        return;
                    }
                    if (!entry && use.name && access) {
                        const auto& trait = session.types.table[expr.trait];
                        if (trait.declaration) entry = member(*trait.declaration, *use.name, true);
                        if (!entry && !expr.builtin.empty()) {
                            const auto kind = expr.builtin == "ptr" || expr.builtin == "len" ? Kind::Method : Kind::Property;
                            builtin(at, kind, hover.spelling(type));
                            return;
                        }
                    }
                    if (!entry && !expr.target.ambiguous) {
                        if (const auto* path = std::get_if<PathExpr>(&syntax)) {
                            entry = declaredTraitPath(*path);
                            if (const auto* base = std::get_if<ExprID>(&path->base); !entry && use.name && base) entry = receiverMember(*base, *use.name);
                        }
                    }
                    expr.resolved = entry;
                    details.resolved[id->index] = entry;
                    if (access) {
                        if (entry) referenceTarget(at, entry->name);
                        else result.referenceSites.try_emplace(at.begin, Navigation::ReferenceSite{at, {}});
                    }
                }
            }
            if (entry) {
                if (entry->typeAlias) {
                    std::optional<HoverBuilder::AliasApplication> alias;
                    if (const auto* expr = std::get_if<ExprID>(&use.node)) alias = hover.aliasApplication(ast.file, *expr);
                    else if (const auto* type = std::get_if<TypeID>(&use.node)) alias = hover.aliasApplication(ast.file, *type);
                    if (alias && alias->name == at) hover.aliasUses.try_emplace(at.begin, std::move(*alias));
                }
                if (operatorPrefix) addItem(*operatorPrefix, *entry);
                if (type == TypeTable::deferred && entry->name.file == ast.file) type = bindings[entry->name.begin];
                const auto* expr = std::get_if<ExprID>(&use.node);
                std::optional<SourceRange> hoverAt;
                if (operatorKeyword && entry->kind == Kind::Operator) {
                    if (expr) {
                        if (const auto* path = std::get_if<PathExpr>(&ast.exprs[expr->index].syntax); path && path->segment.operation)
                            hoverAt = operatorHover(*path->segment.operation, *operatorKeyword);
                    }
                    else if (const auto* id = std::get_if<TypeID>(&use.node)) {
                        if (const auto* path = std::get_if<PathType>(&ast.types[id->index].syntax); path && path->segment.operation)
                            hoverAt = operatorHover(*path->segment.operation, *operatorKeyword);
                    }
                }
                if (expr && entry->kind == Kind::Operator) {
                    const auto* path = std::get_if<PathExpr>(&ast.exprs[expr->index].syntax);
                    if (path && path->segment.operation && path->segment.operation->spelling) {
                        const auto op = session.names.text(*path->segment.operation->spelling);
                        if (op == "==" || op == "<" || op == ">") {
                            referenceTarget(at, entry->name);
                            if (operatorPrefix) referenceTarget(*operatorPrefix, entry->name);
                        }
                    }
                }
                if (expr && declarations.primary(ast.file, *expr) == &use)
                    insert(at, *entry, type, false, {}, *expr, hoverAt);
                else insert(at, *entry, type, false, {}, {}, hoverAt);
            }
            else if (target.status == NameStatus::Builtin && target.kind == "type") {
                auto spelling = declarations.text(at);
                auto documentation = hover.builtinTypeDocumentation(spelling);
                builtin(at, Kind::Type, std::move(spelling), std::move(documentation));
            }
            else if (target.kind == "compiler") builtin(at, Kind::Macro, declarations.text(at));
            else if (target.identity) {
                if (const auto* keyword = std::get_if<CKeywordType>(&*target.identity))
                    cType(at, *keyword);
            }
        }

        inline void cType(SourceRange at, CKeywordType keyword) {
            const auto local = declarations.text(at);
            auto prefix = std::string{};
            if (auto found = hover.visibleBindings.find(at.begin); found != hover.visibleBindings.end()) {
                const auto& binding = found->second;
                prefix = binding.alias ? "(alias = " + binding.original + ") " : binding.reexport ? "export " : "import ";
            }
            auto native = std::string(keyword.name);
            std::ranges::replace(native, '_', ' ');
            builtin(at, Kind::Type, prefix + local + " = " + std::string(keyword.primitive));
            result.hovers.at(at.begin).prototype = "(C) " + native;
        }

        inline SourceRange source(TypeOrExpr id) const {
            if (auto type = std::get_if<TypeID>(&id)) return ast.types[type->index].source;
            return ast.exprs[std::get<ExprID>(id).index].source;
        }

        inline bool ownsIndex(ExprID id, const IndexExpr& index) {
            auto mutableIndex = [&](DeclarationRef ref) {
                const auto* op = declarations.find(ref);
                return op && op->runtime && !op->runtime->items.empty() && op->runtime->items.front().mutableReceiver && declarations.text(op->name) == "op[]!";
            };
            const auto& target = expressions[id.index].target;
            if (target.ref) return mutableIndex(*target.ref);
            if (target.ambiguous) return false;
            const auto& table = session.types.table;
            const auto form = table[table.valueType(expressions[index.operand.index].type)].form;
            if (form == TypeForm::Array) return true;
            if (form == TypeForm::Slice || form == TypeForm::Pointer) return false;

            // An uninstantiated body has no selected operator. Only grant
            // storage through a declared array or a known self! subscript.
            const auto type = details.written(index.operand);
            if (type.ends_with(']')) return !type.ends_with("[]");
            const auto* base = details.resolved[details.origin(index.operand).index];
            if (!base || !base->type) return false;
            const auto file = base->name.file;
            const auto& tree = session.index->files.at(file)->ast;
            TypeOrExpr owner = *base->type;
            while (const auto* t = std::get_if<TypeID>(&owner)) {
                const auto& syntax = tree.types[t->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) owner = group->type;
                else if (const auto* q = std::get_if<QualifierType>(&syntax); q && session.names.text(q->qualifier) == "!") owner = q->type;
                else break;
            }
            const auto* use = declarations.primary(file, owner);
            const auto* ref = use && use->target.identity ? std::get_if<DeclarationRef>(&*use->target.identity) : nullptr;
            if (!ref) return false;
            const auto it = session.index->members.find({ref->file, ref->declaration.index});
            return it != session.index->members.end() && std::ranges::any_of(it->second.operators, mutableIndex);
        }

        // In comparisons and compile-time arguments the parser keeps T! and
        // x! as postfix expressions until the operand's name is resolved.
        inline bool typeOperand(ExprID id, bool throughQualifiers = false) const {
            for (;;) {
                id = details.ungroup(id);
                const auto& syntax = ast.exprs[id.index].syntax;
                if (std::holds_alternative<TypeOperandExpr>(syntax)) return true;
                if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) return session.names.text(literal->spelling) == "void";
                if (const auto* index = std::get_if<IndexExpr>(&syntax); index && !index->slice) id = index->operand;
                else if (const auto* call = std::get_if<CallExpr>(&syntax)) id = call->callee;
                else if (const auto* qualifier = std::get_if<PostfixExpr>(&syntax);
                    throughQualifiers && qualifier && session.names.text(qualifier->operation) == "!") id = qualifier->operand;
                else break;
            }
            const auto* use = declarations.primary(ast.file, id);
            if (!use) return false;
            const auto it = result.items.find(use->range.begin);
            if (it == result.items.end()) return false;
            const auto kind = it->second.kind;
            return kind == Kind::Type || kind == Kind::Struct || kind == Kind::Enum || kind == Kind::Interface || kind == Kind::TypeParameter;
        }

        inline bool directStorage(ExprID id) {
            for (;;) {
                id = details.ungroup(id);
                const auto& syntax = ast.exprs[id.index].syntax;
                if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                    if (member->dereference) return false;
                    id = member->operand;
                }
                else if (const auto* index = std::get_if<IndexExpr>(&syntax)) {
                    if (!ownsIndex(id, *index)) return false;
                    id = index->operand;
                }
                else return !std::holds_alternative<PrefixExpr>(syntax) && !std::holds_alternative<CallExpr>(syntax);
            }
        }

        inline void modification(ExprID id, bool method = false) {
            const bool mutableClosure = method && expressions[details.ungroup(id).index].mutableClosure;
            // A subscript's arguments do not name the place being assigned.
            for (;;) {
                const auto& syntax = ast.exprs[id.index].syntax;
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) id = group->expression;
                else if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) id = prefix->operand;
                else if (const auto* postfix = std::get_if<PostfixExpr>(&syntax)) id = postfix->operand;
                else if (const auto* index = std::get_if<IndexExpr>(&syntax)) id = index->operand;
                else if (const auto* call = std::get_if<CallExpr>(&syntax); call && !method) id = call->callee;
                else break;
            }
            if (method && !mutableClosure) {
                const auto* entry = expressions[id.index].resolved;
                if (!entry || entry->kind != Kind::Method || !entry->runtime) return;
                if (!std::ranges::any_of(entry->runtime->items, [](const Parameter& p) { return p.receiver && p.mutableReceiver && !p.transfer; })) return;
            }
            if (const auto* use = declarations.primary(ast.file, id)) {
                auto it = result.highlights.find(use->range.begin);
                if (it != result.highlights.end()) it->second.modified = true;
            }
        }

        inline void operatorColor(const OperatorName& op, std::size_t start, std::size_t end, bool declaration) {
            auto name = details.token(start, end, "op");
            if (!name) return;
            if (op.spelling) {
                const auto spelling = session.names.text(*op.spelling);
                const auto suffix = details.token(name->end, end);
                if (suffix && result.source.bytes().substr(suffix->begin).starts_with(spelling)) {
                    const auto stop = suffix->begin + spelling.size();
                    if (result.source.lineIndex(stop) == result.source.lineIndex(name->begin)
                        && llvm::StringRef(result.source.bytes().substr(name->end, suffix->begin - name->end)).trim().empty())
                        name->end = stop;
                    else result.highlights.insert_or_assign(suffix->begin, Navigation::Highlight{{ast.file, suffix->begin, stop}, Kind::OperatorName, false, false, declaration});
                }
            }
            result.highlights.insert_or_assign(name->begin, Navigation::Highlight{*name, Kind::OperatorName, false, false, declaration});
        }

        inline SourceRange operatorHover(const OperatorName& op, SourceRange keyword) {
            const auto horizontalGap = [&](std::size_t first, std::size_t last) {
                return last >= first && result.source.bytes().substr(first, last - first).find_first_not_of(" \t") == std::string_view::npos;
            };
            if (op.conversion) {
                const auto target = source(*op.conversion).begin;
                if (horizontalGap(keyword.end, target)) keyword.end = target;
                return keyword;
            }
            if (!op.spelling) return keyword;
            auto rest = session.names.text(*op.spelling);
            std::vector<SourceRange> parts{keyword};
            // CST leaves delimit the operator even when the lexer combined its
            // last angle with the first character of a compile-time argument list.
            for (auto child : parsed.nodes[op.at.origin].children) {
                const auto& leaf = parsed.nodes[child].leaf;
                if (!leaf || leaf->range.begin < keyword.end) continue;
                const auto text = declarations.text(leaf->range);
                if (text.empty() || !rest.starts_with(text)) break;
                if (horizontalGap(parts.back().end, leaf->range.begin)) parts.back().end = leaf->range.end;
                else parts.push_back(leaf->range);
                rest.remove_prefix(text.size());
                if (rest.empty()) break;
            }
            if (!rest.empty()) return keyword;
            const auto first = parts.front();
            if (parts.size() > 1) operatorHoverGroups.push_back(std::move(parts));
            return first;
        }

        inline void syntaxColors() {
            auto type = [&](SourceRange at) { result.highlights.try_emplace(at.begin, Navigation::Highlight{at, Kind::Type}); };
            auto symbol = [&](std::size_t start, std::size_t end, std::string_view word) {
                if (auto at = details.token(start, end, word)) type(*at);
            };
            using K = CSTKind;
            for (const auto& site : result.symbolSites) {
                const auto& [role, word] = site.group;
                if (word != "auto" && word != "void") continue;
                auto describe = [&](Kind kind, std::string code, std::string docs) {
                    result.highlights.insert_or_assign(site.begin, Navigation::Highlight{site, kind});
                    result.hovers.insert_or_assign(site.begin, Navigation::Hover{site, std::move(code), std::move(docs)});
                };
                if (role == K::DupDecl) {
                    describe(Kind::Keyword, "dup = " + word, word == "auto" ?
                        "Allows implicit duplication of this type." : "Disables duplication of this type.");
                }
                else if (role == K::Destructuring && word == "void")
                    describe(Kind::Keyword, "(skip) void", "Skips this field or element without binding, moving or duplicating it.");
                else if (word == "auto" && (role == K::Argument || role == K::ComptimeArgument))
                    describe(Kind::Literal, "(default) auto", "Uses the default value of this parameter. A parameter pack uses all its defaults.");
                else if (word == "auto" && role == K::PositionalInitializer)
                    describe(Kind::Literal, "(default) auto", "Uses the default value of each corresponding field.");
                else if (role == K::BuiltinType || role == K::Destructuring || role == K::ArrayType) {
                    type(site);
                    result.hovers.try_emplace(site.begin, Navigation::Hover{site, word, role == K::ArrayType ?
                        "The array length is inferred from context." : hover.builtinTypeDocumentation(word)});
                }
            }
            // The parser splits nested >> and the two halves of op<<type T>.
            for (const auto& node : parsed.nodes) {
                const bool angles = node.kind == K::ComptimeParameters || node.kind == K::ComptimeArguments;
                const bool parameter = node.kind == K::Parameter || node.kind == K::ComptimeParameter;
                if (!angles && !parameter) continue;
                for (auto child : node.children) {
                    const auto& leaf = parsed.nodes[child].leaf;
                    if (!leaf) continue;
                    const auto word = declarations.text(leaf->range);
                    if ((angles && (word == "<" || word == ">")) || (parameter && word == "...")) type(leaf->range);
                }
            }
            if (auto it = declarations.parameterMarkers.find(ast.file); it != declarations.parameterMarkers.end())
                for (auto at : it->second) symbol(at.begin, at.end, "");
            for (const auto& node : ast.types) {
                const auto at = node.source;
                if (std::holds_alternative<BuiltinType>(node.syntax)) type(at);
                if (const auto* q = std::get_if<QualifierType>(&node.syntax))
                    symbol(source(q->type).end, at.end, session.names.text(q->qualifier));
                if (const auto* iterator = std::get_if<IteratorType>(&node.syntax))
                    symbol(source(iterator->yielded).end, source(iterator->returned).begin, "~>");
                if (const auto* range = std::get_if<RangeType>(&node.syntax))
                    symbol(source(range->first).end, source(range->last).begin, range->inclusive ? "..=" : "..");
                if (const auto* array = std::get_if<ArrayType>(&node.syntax)) {
                    symbol(source(array->element).end, at.end, "[");
                    symbol(array->length ? source(*array->length).end : source(array->element).end, at.end, "]");
                    if (array->inferLength) symbol(source(array->element).end, at.end, "auto");
                }
                if (const auto* slice = std::get_if<SliceType>(&node.syntax)) {
                    symbol(source(slice->element).end, at.end, "[");
                    symbol(source(slice->element).end, at.end, "]");
                }
                if (const auto* closure = std::get_if<ClosureType>(&node.syntax)) {
                    const auto end = source(closure->result).begin;
                    symbol(at.begin, end, "[");
                    symbol(closure->captures.empty() ? at.begin : source(closure->captures.back()).end, end, "]");
                }
            }
            for (const auto& node : ast.decls) {
                if (const auto* dtor = std::get_if<DestructorDecl>(&node.syntax); dtor && dtor->receiver) {
                    const auto name = dtor->receiver->at.source;
                    symbol(node.source.begin, name.begin, "~");
                    if (dtor->mutableReceiver) symbol(name.end, node.source.end, "!");
                }
                if (const auto* op = std::get_if<OperatorDecl>(&node.syntax))
                    operatorColor(op->operation, node.source.begin, op->parameters.at.source.begin, true);
            }
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& node = ast.exprs[i];
                if (const auto* path = std::get_if<PathExpr>(&node.syntax); path && path->segment.operation)
                    operatorColor(*path->segment.operation, source(path->base).end, node.source.end, false);
                if (const auto* assignment = std::get_if<AssignmentExpr>(&node.syntax)) modification(assignment->left);
                if (const auto* postfix = std::get_if<PostfixExpr>(&node.syntax)) {
                    const auto word = session.names.text(postfix->operation);
                    if (word == "!" && typeOperand(postfix->operand)) symbol(source(postfix->operand).end, node.source.end, word);
                    else if (word == "++" || word == "--" || (word == "!" && directStorage(postfix->operand))) modification(postfix->operand);
                    if (word == "!" && typeOperand(postfix->operand, true)) details.ambiguousTypeConstructors.insert(i);
                }
                if (const auto* index = std::get_if<IndexExpr>(&node.syntax); index && !index->slice
                    && typeOperand(index->operand, true) && !details.wholeTypePack(index->operand))
                    details.ambiguousTypeConstructors.insert(i);
                if (const auto* call = std::get_if<CallExpr>(&node.syntax)) {
                    modification(call->callee, true);
                    if (typeOperand(call->callee, true) && std::ranges::all_of(call->arguments.items, [&](const Argument& arg) {
                        if (!arg.value || arg.name || arg.expansion || arg.useDefault) return false;
                        const auto& argument = ast.exprs[arg.value->index].syntax;
                        const auto* transfer = std::get_if<PrefixExpr>(&argument);
                        return typeOperand(transfer && session.names.text(transfer->operation) == "~" ? transfer->operand : *arg.value, true);
                    })) details.ambiguousTypeConstructors.insert(i);
                }
            }
        }

        static inline void append(Navigation::Hover& value, const Navigation::Hover& part) {
            if (part.code.empty()) return;
            auto appendLines = [](std::string& text, const std::string& lines) {
                if (lines.empty() || text == lines) return;
                if (!text.empty()) text += '\n';
                text += lines;
            };
            appendLines(value.code, part.code);
            appendLines(value.details, part.details);
            if (!part.documentation.empty() && value.documentation != part.documentation) {
                if (!value.documentation.empty()) value.documentation += "\n\n";
                value.documentation += part.documentation;
            }
        }

        inline Navigation::Hover condition(SourceRange at, ExprID operand) {
            const auto& expr = expressions[operand.index];
            if (expr.condition.ref) {
                if (const auto* entry = declarations.find(*expr.condition.ref))
                    return hover.describe(at, *entry, expr.type, expr.conditionCalls, details.receiverContext(*entry, operand));
            }
            if (expr.condition.ambiguous) return {at};
            const auto declared = details.sourceOperandType(operand);
            auto shape = ExpressionHovers::ungroupType(declared);
            if (!shape.ends_with('?')) {
                if (auto expanded = details.expandedAlias(operand); !expanded.empty())
                    shape = ExpressionHovers::ungroupType(std::move(expanded));
            }
            auto builtin = [&](const std::string& name) -> Navigation::Hover {
                return {at, "bool " + name + ":op if(self)", "Built-in operator."};
            };
            if (!declared.empty() && (shape == "bool" || shape.ends_with('?'))) {
                bool compatible = true;
                details.each(operand, [&](ExpressionHovers::Instance, const TypedExpression& value) {
                    const auto& type = session.types.table[value.type];
                    if (value.type != TypeTable::deferred && (value.condition || (type.name != "bool" && type.form != TypeForm::Nullable)))
                        compatible = false;
                });
                if (compatible) return builtin(declared);
            }
            const auto& type = session.types.table[expr.type];
            if (type.name == "bool" || type.form == TypeForm::Nullable || type.form == TypeForm::TraitImplementation) {
                if (auto name = hover.spelling(expr.type); !name.empty()) return builtin(name);
            }
            return {at};
        }

        // Implicit calls keep the syntax color and hover of the keyword or
        // compound operator that invokes them.
        inline void operatorUse(SourceRange at, const Target& target) {
            addDefinitions(at, Kind::Operator, target);
        }

        inline Navigation::Hover iterationHover(SourceRange at, ExprID operand, const IterationFact& fact, bool loop, bool discard, bool symbolic) {
            if (fact.pack) return {at, "in", "Expands the parameter pack and runs the loop body once for each element."};
            const auto& table = symbolic ? session.genericDefinitions->types.table : session.types.table;
            const auto spell = [&](SemanticTypeID type) { return symbolic ? details.symbolicArgument(type) : hover.spelling(type); };
            const auto owner = table.valueType(fact.operand->type);
            const auto& shape = table[owner];
            if (const auto* entry = fact.operand->iterationOperator ? expressionTarget(*fact.operand->iterationOperator) : nullptr) {
                auto context = details.receiverContext(*entry, operand);
                if (entry->owner && shape.declaration) {
                    const auto [file, decl] = *shape.declaration;
                    const auto& node = session.index->files.at(file)->ast.decls[decl].syntax;
                    const auto* type = std::get_if<TypeDecl>(&node);
                    if (type && type->parameters && &*type->parameters == entry->owner && shape.parts.size() == entry->owner->items.size()) {
                        for (std::size_t i = 0; i < entry->owner->items.size(); ++i) {
                            const auto& param = entry->owner->items[i];
                            if (!param.name) continue;
                            auto name = declarations.text(param.name->at.source);
                            if (std::ranges::none_of(context.supplied, [&](const auto& item) { return item.first == name; }))
                                context.supplied.emplace_back(std::move(name), param.pack && !symbolic ? hover.argumentSpelling(shape.parts[i]) : spell(shape.parts[i]));
                        }
                    }
                }
                return hover.describe(at, *entry, {}, {}, context);
            }
            const auto input = spell(owner);
            if (input.empty()) return {at};
            if (shape.form == TypeForm::Iterator)
                return {at, "in " + input + " → " + input, !loop ? "Returns the iterator itself."
                    : discard ? "Resumes the iterator and discards each yielded value."
                    : "Resumes the iterator and binds each yielded value to the loop variable."};
            const bool slice = shape.form == TypeForm::Slice;
            if (!slice && shape.form != TypeForm::Array && shape.form != TypeForm::Range && shape.form != TypeForm::InclusiveRange) return {at};
            const auto& iterator = table[fact.iterator];
            if (iterator.form != TypeForm::Iterator) return {at};
            const auto output = spell(fact.iterator);
            if (output.empty()) return {at};
            const auto& yielded = table[iterator.parts.front()];
            // A slice can yield mutable pointers through its ordinary read-only receiver.
            const bool mut = !slice && yielded.form == TypeForm::Pointer && table[yielded.parts.front()].form == TypeForm::Mutable;
            const bool valueReceiver = slice || shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange;
            const auto receiver = valueReceiver ? "~self" : mut ? "self!" : "self";
            return {at, output + " " + input + (mut ? ":op in!(" : ":op in(") + receiver + ")", "Built-in operator."};
        }

        inline void iterationKeyword(std::size_t begin, ExprID operand, bool loop = false, bool discard = false) {
            const auto token = details.token(begin, ast.exprs[operand.index].source.begin, "in");
            if (!token) return;
            if (const auto found = iterations.find(operand.index); found != iterations.end()) {
                const auto& facts = found->second;
                const auto fixed = [&](const std::optional<IterationFact>& fact, bool symbolic) {
                    if (!fact) return false;
                    auto value = iterationHover(*token, operand, *fact, loop, discard, symbolic);
                    if (value.code.empty()) return false;
                    if (fact->operand && fact->operand->iterationOperator) {
                        Target target;
                        target.record(fact->operand->iterationOperator);
                        operatorUse(*token, target);
                    }
                    result.hovers.try_emplace(token->begin, std::move(value));
                    return true;
                };
                if (fixed(facts.file, false) || fixed(facts.declared, true)) return;
                ObservedHover candidates;
                for (const auto& [instance, fact] : facts.instances) {
                    auto value = iterationHover(*token, operand, fact, loop, discard, false);
                    if (value.code.empty()) continue;
                    const auto target = fact.operand ? fact.operand->iterationOperator : std::nullopt;
                    candidates.add(instance, std::move(value.code), std::move(value.documentation), Kind::Keyword, target);
                    if (!value.details.empty()) candidates.rows.add({}, std::move(value.details), instance);
                }
                // Keep grammatical coloring and document highlights independent of the resolved operator.
                operatorUse(*token, candidates.targets);
                auto display = hover.format(candidates.rows);
                if (!display.empty()) {
                    result.hovers.try_emplace(token->begin, Navigation::Hover{*token, std::move(display), candidates.docs.value_or("")});
                    return;
                }
            }
            const auto* name = declarations.primary(ast.file, details.ungroup(operand));
            if (loop && name && name->target.kind == "pack" && !name->expansion)
                result.hovers.try_emplace(token->begin, Navigation::Hover{*token, {}, "Expands the parameter pack and runs the loop body once for each element."});
        }

        inline void conditionKeyword(SourceRange source, ExprID operand, std::string_view keyword = "if") {
            auto token = details.token(source.begin, ast.exprs[operand.index].source.begin, keyword);
            if (!token) return;
            if (std::holds_alternative<TraitQueryExpr>(ast.exprs[details.ungroup(operand).index].syntax)) {
                const auto test = declarations.text(ast.exprs[operand.index].source);
                result.hovers.try_emplace(token->begin,
                    Navigation::Hover{*token, std::string(keyword) + " " + test, "Tests whether the type implements the trait."});
                return;
            }
            if (const auto* symbolic = details.definitionFacts[operand.index]; symbolic && symbolic->condition) {
                if (const auto* entry = expressionTarget(*symbolic->condition)) {
                    addItem(*token, *entry);
                    result.hovers.try_emplace(token->begin, hover.describe(*token, *entry, {}, {}, details.receiverContext(*entry, operand)));
                    return;
                }
            }
            const auto declared = details.sourceOperandType(operand);
            if (!details.instances[operand.index].empty() && declared != "bool" && !declared.ends_with('?')) {
                ObservedHover candidates;
                for (const auto& [instance, value] : details.instances[operand.index]) {
                    if (value->type.index <= TypeTable::inferred.index) continue;
                    if (const auto* entry = value->condition ? expressionTarget(*value->condition) : nullptr) {
                        candidates.add(instance, entry->signature, hover.documentation(entry->documentation.value_or(entry->name)), Kind::Keyword, value->condition);
                    }
                    else {
                        const auto& shape = session.types.table[value->type];
                        if (shape.name != "bool" && shape.form != TypeForm::Nullable && shape.form != TypeForm::TraitImplementation) continue;
                        auto type = hover.spelling(value->type);
                        if (!type.empty()) candidates.add(instance, "bool " + type + ":op if(self)", "Built-in operator.", Kind::Keyword);
                    }
                }
                if (observed(*token, candidates, Kind::Keyword)) return;
            }
            operatorUse(*token, expressions[operand.index].condition);
            auto value = condition(*token, operand);
            if (!value.code.empty()) result.hovers.try_emplace(token->begin, std::move(value));
        }

        inline void keywords() {
            for (const auto& token : result.tokens) {
                if (token.kind != TokenKind::Keyword) continue;
                const auto word = declarations.text(token);
                if (word == "public" || word == "private") {
                    result.highlights.try_emplace(token.begin, Navigation::Highlight{token, Kind::Keyword});
                    result.hovers.try_emplace(token.begin, Navigation::Hover{token, std::string(word), {}});
                }
            }
            for (const auto& node : ast.stmts) {
                if (const auto* branch = std::get_if<IfStmt>(&node.syntax); branch && !branch->head.type)
                    conditionKeyword(node.source, branch->head.condition);
                if (const auto* loop = std::get_if<ForStmt>(&node.syntax); loop && loop->head) {
                    if (const auto* head = std::get_if<CStyleFor>(&*loop->head)) conditionKeyword(node.source, head->condition, "for");
                    if (const auto* head = std::get_if<ConditionHead>(&*loop->head); head && !head->type)
                        conditionKeyword(node.source, head->condition, "for");
                    if (const auto* head = std::get_if<IteratorFor>(&*loop->head))
                        iterationKeyword(head->name ? head->name->at.source.end : head->at.source.begin, head->iterable, true, !head->name);
                }
            }
            for (const auto& node : ast.decls) {
                std::visit([&](const auto& decl) {
                    if constexpr (requires { decl.condition; })
                        if (decl.condition) conditionKeyword(decl.condition->at.source, decl.condition->expression);
                },
                    node.syntax);
                if (const auto* impl = std::get_if<TraitImplementationDecl>(&node.syntax)) {
                    auto token = details.token(node.source.begin, impl->body.at.source.begin, "trait");
                    if (!token) continue;
                    auto signature = declarations.text({ast.file, token->begin, impl->body.at.source.begin});
                    result.hovers.emplace(token->begin, Navigation::Hover{*token, llvm::StringRef(signature).rtrim().str(), hover.documentation(node.source)});
                }
            }
        }

        inline bool sourceNumeric(ExprID operand, const std::string& type) {
            if (TypeTable::width(type)) return true;
            operand = details.origin(operand);
            const auto* entry = details.resolved[operand.index];
            if (!entry || !entry->type) return false;
            const auto file = entry->name.file;
            const auto& tree = session.index->files.at(file)->ast;
            TypeOrExpr id = *entry->type;
            while (const auto* typeID = std::get_if<TypeID>(&id)) {
                const auto& syntax = tree.types[typeID->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) id = group->type;
                else if (const auto* qual = std::get_if<QualifierType>(&syntax); qual && session.names.text(qual->qualifier) == "!")
                    id = qual->type;
                else break;
            }
            const auto* use = declarations.primary(file, id);
            const auto* parameter = use ? declarations.find(use->target) : nullptr;
            return parameter && parameter->kind == Kind::TypeParameter;
        }

        static inline std::string typeLine(std::string_view type) {
            if (type.find_first_of("\r\n") == std::string_view::npos) return std::string(type);
            std::string text;
            for (llvm::StringRef parts(type); !parts.empty();) {
                const auto [line, rest] = parts.split('\n');
                if (const auto trimmed = line.trim(); !trimmed.empty()) {
                    if (!text.empty()) text += ' ';
                    text += trimmed.str();
                }
                parts = rest;
            }
            return text;
        }

        inline void prefixOperation(ExprID id, SourceRange at, const PrefixExpr& prefix, std::string_view op) {
            const auto& table = session.types.table;
            const auto operand = prefix.operand;
            const bool mutableAddress = op == "&" && details.mutableMarker(operand);
            auto description = op == "&" ? mutableAddress ? "Takes the address of the place with mutable access." :
                "Takes the address of the place." : op == "*" ? "Accesses the place pointed to by the pointer." :
                op == "+" ? "Returns the operand unchanged." : "Destroys the value of the place immediately.";
            auto signature = [&](std::string owner, const std::string& returns) {
                if (owner.empty() || returns.empty()) return std::string{};
                if (op == "&") owner = ExpressionHovers::suffixBase(std::move(owner));
                return std::string(op) + typeLine(owner) + (mutableAddress ? "!" : "") + " → " + typeLine(returns);
            };
            auto owner = details.sourceOperandType(operand);
            auto returns = op == "~" ? std::string("void") : details.prefixType(prefix, owner);
            bool checked = false;
            bool valid = false;
            HoverBuilder::Results concrete;
            details.each(id, [&](ExpressionHovers::Instance instance, const TypedExpression& value) {
                if (value.type == TypeTable::deferred) return;
                checked = true;
                if (value.type == TypeTable::error || value.target || table[value.type].name == "^") return;
                if (op == "~" && table[value.type].name != "void") return;
                valid = true;
                if (owner.empty() || returns.empty()) {
                    const auto raw = op == "+" ? value.type : details.checked(operand, instance).type;
                    concrete.add({}, signature(owner.empty() ? hover.spelling(raw) : owner, hover.spelling(value.type)), instance);
                }
            });
            if (checked && !valid) return;
            if (!checked) {
                if (op == "~" && potentialVoidMarkers.contains(id.index)) return;
                if ((op == "&" || op == "~") && !details.writtenPlace(operand)) return;
                if (op == "+" && !sourceNumeric(operand, owner)) return;
            }
            auto code = signature(std::move(owner), returns);
            if (code.empty()) code = hover.format(concrete);
            if (!code.empty()) result.prefixHovers.emplace(at.begin, Navigation::Hover{at, std::move(code), description});
        }

        // A source type describes a built-in operand only when its instances
        // agree that no conversion was needed. Result types can be different,
        // for example for comparisons, condition tests and pointer subtraction.
        inline void symbolicOperand(ExprID operation, ExprID operand, std::string& input, std::string* output = nullptr) {
            bool usable = false, unchanged = true, sameResult = true;
            if (details.instances[operation.index].empty()) return;
            details.each(operation, [&](ExpressionHovers::Instance instance, const TypedExpression& value) {
                if (value.type.index <= TypeTable::inferred.index || value.target) return;
                usable = true;
                const auto& arg = details.checked(operand, instance);
                unchanged &= arg.conversions.empty();
                sameResult &= arg.type == value.type;
                if (const auto* prefix = std::get_if<PrefixExpr>(&ast.exprs[operation.index].syntax);
                    prefix && session.names.text(prefix->operation) == "!" && session.types.table[arg.type].name == "bool")
                    sameResult = false;
            });
            if (!usable || !unchanged) return;
            if (auto type = details.sourceOperandType(operand); !type.empty()) {
                input = std::move(type);
                if (output && sameResult) *output = input;
            }
        }

        inline bool observedOperator(ExprID id, SourceRange at, std::string_view op, ExprID left, std::optional<ExprID> right,
            const IndexExpr* index, bool assignment, bool cast, bool comparison) {
            if (details.instances[id.index].empty() || op == "&&" || op == "||") return false;
            const auto owner = details.sourceOperandType(left);
            const auto numericLiteral = [&](ExprID id) {
                const auto* leaf = std::get_if<LiteralExpr>(&ast.exprs[details.ungroup(id).index].syntax);
                return leaf && (leaf->tokenKind == TokenKind::Integer || leaf->tokenKind == TokenKind::Float);
            };
            const bool primitive = TypeTable::width(owner);
            const bool otherPrimitive = right && TypeTable::width(details.sourceOperandType(*right));
            const bool known = index ? !details.written(id).empty()
                : (primitive && (!right || otherPrimitive || numericLiteral(*right))) || (otherPrimitive && numericLiteral(left));
            bool custom = false, builtin = false;
            Target targets;
            for (const auto& [instance, value] : details.instances[id.index]) {
                if (value->type.index <= TypeTable::inferred.index) continue;
                targets.record(value->target);
                targets.record(value->equalityOperator);
                custom |= value->target.has_value() || value->equalityOperator.has_value();
                builtin |= !value->target && !value->equalityOperator;
            }
            if (cast) {
                if (!custom || (targets.ref && !builtin && known)) return false;
                addDefinitions(at, Kind::Operator, targets);
                return true;
            }
            if (!builtin && targets.ref == expressions[id.index].definitionTarget.ref && targets.ref) return false;
            if (known && !custom) return false;
            ObservedHover candidates;
            if (!custom) candidates.rows.dependencies = details.dependencies(id);
            for (const auto& [instance, value] : details.instances[id.index]) {
                if (value->type.index <= TypeTable::inferred.index) continue;
                const auto target = value->target ? value->target : value->equalityOperator;
                if (const auto* entry = target ? expressionTarget(*target) : nullptr) {
                    const auto docs = entry->documentation.value_or(entry->name);
                    const bool modified = entry->runtime && !entry->runtime->items.empty() && entry->runtime->items.front().mutableReceiver;
                    candidates.add(instance, entry->signature, hover.documentation(docs), Kind::Operator, target, modified);
                    if (value->target && value->equalityOperator && value->target != value->equalityOperator) {
                        if (const auto* equality = expressionTarget(*value->equalityOperator))
                            candidates.add(instance, equality->signature, hover.documentation(equality->documentation.value_or(equality->name)), Kind::Operator, value->equalityOperator);
                    }
                    continue;
                }
                const auto operand = [&](ExprID expr) {
                    const auto& checked = details.checked(expr, instance);
                    return hover.spelling(checked.conversions.empty() ? checked.type : checked.conversions.back().target);
                };
                const auto from = operand(left);
                auto returns = assignment ? from : hover.spelling(value->type);
                if (from.empty() || returns.empty()) continue;
                std::string code;
                if (index) {
                    if (details.slicing(*index)) code = returns + " " + from + ":op[..](self, usize..usize range)";
                    else code = returns + "* " + from + ":op[](self, usize index)";
                }
                else if (right) {
                    auto other = operand(*right);
                    if (other.empty()) continue;
                    code = returns + " " + from + ":op" + std::string(op) + "(self, " + other + " other)";
                }
                else code = returns + " " + from + ":op" + std::string(op) + "(self)";
                candidates.add(instance, std::move(code), "Built-in operator.", Kind::Operator);
            }
            if (!observed(at, candidates, Kind::Operator)) return false;
            if (comparison) {
                if (builtin) result.referenceSites.try_emplace(at.begin, Navigation::ReferenceSite{at, {}});
                else for (auto ref : targets.definitions)
                    if (const auto* entry = expressionTarget(ref)) referenceTarget(at, entry->name);
            }
            if (index) if (const auto close = details.token(source(index->index).end, ast.exprs[id.index].source.end, "]"))
                addDefinitions(*close, Kind::Operator, targets);
            return true;
        }

        inline void operation(std::size_t i) {
            const auto& node = ast.exprs[i];
            const auto& checked = expressions[i];
            if (const auto* branch = std::get_if<IfExpr>(&node.syntax); branch && !branch->head.type)
                return conditionKeyword(node.source, branch->head.condition);
            if (const auto* iteration = std::get_if<IterationExpr>(&node.syntax))
                return iterationKeyword(node.source.begin, iteration->operand);
            if (checked.builtin == "type-comparison") return;
            const auto target = checked.definitionTarget.ref ? checked.definitionTarget.ref : checked.target.ref;
            const auto* entry = target ? declarations.find(*target) : nullptr;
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
            const auto token = details.token(start, node.source.end);
            if (!token) return;
            auto op = declarations.text(*token);
            if (op == "in" || op == "dup" || op == "=" || op == ":=") return;
            if (assignment && op.ends_with('=')) op.pop_back();
            if (op == "!=") op = "==";
            const bool inclusive = op == ">=" || op == "<=";
            if (inclusive) op.pop_back();
            const bool friendlyPrefix = prefix && !entry && (op == "&" || op == "*" || op == "+" || op == "~");
            if (!friendlyPrefix && observedOperator(ExprID{i}, *token, op, *left, right, index, assignment != nullptr,
                cast != nullptr, std::holds_alternative<ComparisonExpr>(node.syntax))) return;
            if (friendlyPrefix) return prefixOperation(ExprID{i}, *token, *prefix, op);
            if (checked.target.ambiguous) return;
            Navigation::Hover value{*token};
            if (entry) {
                if (std::holds_alternative<ComparisonExpr>(node.syntax)) referenceTarget(*token, entry->name);
                if (assignment) addItem(*token, *entry);
                else insert(*token, *entry, checked.type, false, checked.calls);
                if (index) {
                    if (auto close = details.token(source(index->index).end, node.source.end, "]")) addItem(*close, *entry);
                }
                const auto declaredOnRight = entry->runtime && !entry->runtime->items.empty() && !entry->runtime->items.front().receiver;
                const auto receiver = right && (declaredOnRight || checked.comparisonReversed) ? *right : *left;
                value = hover.describe(*token, *entry, checked.type, checked.calls, details.receiverContext(*entry, receiver));
                if (checked.equality.ref) {
                    if (const auto* equality = declarations.find(*checked.equality.ref)) {
                        const auto equalityReceiver = right && checked.equalityReversed ? *right : *left;
                        referenceTarget(*token, equality->name);
                        append(value, hover.describe(*token, *equality, {}, checked.equalityCalls, details.receiverContext(*equality, equalityReceiver)));
                    }
                }
            }
            if (cast && !entry) return;
            if (!entry || checked.builtin == "inclusive-comparison") {
                const auto& lhs = expressions[left->index];
                auto owner = hover.spelling(lhs.converted);
                auto other = right ? hover.spelling(expressions[right->index].converted) : std::string{};
                auto returns = hover.spelling(checked.type);
                if (!entry && op != "&&" && op != "||") {
                    const bool comparison = std::holds_alternative<ComparisonExpr>(node.syntax);
                    const auto writtenLeft = details.sourceOperandType(*left);
                    const bool symbolicResult = !comparison && (!right || op == "<<" || op == ">>"
                        || writtenLeft == details.sourceOperandType(*right)
                        || ((op == "+" || op == "-") && writtenLeft.ends_with('*')));
                    symbolicOperand(ExprID{i}, *left, owner, symbolicResult ? &returns : nullptr);
                    if (right) symbolicOperand(ExprID{i}, *right, other);
                }
                if (index) {
                    // The checker may only have seen one instantiation of T[].
                    // Use the same element spelling as the receiver's hover.
                    if (auto element = details.written(ExprID{i}); !element.empty()) {
                        owner = details.written(*left);
                        returns = std::move(element);
                    }
                }
                if (op == "&&" || op == "||") {
                    if (returns != "bool") return;
                }
                else if (owner.empty() || returns.empty() || (right && other.empty())) return;
                if (assignment) returns = owner;
                auto builtin = [&](std::string signature) {
                    append(value, {*token, std::move(signature), "Built-in operator."});
                };
                if (prefix && op == "!" && lhs.condition.ref) {
                    operatorUse(*token, lhs.condition);
                    append(value, condition(*token, *left));
                }
                else if (index) {
                    if (details.slicing(*index)) builtin(returns + " " + owner + ":op[..](self, usize..usize range)");
                    else builtin(returns + "* " + owner + ":op[](self, usize index)");
                }
                else if (right && (op == "&&" || op == "||")) {
                    Target testOperator;
                    for (auto operand : {*left, *right}) {
                        const auto& expr = expressions[operand.index];
                        testOperator.record(expr.condition.ref);
                        if (session.types.table[expr.type].name == "bool") continue;
                        auto test = condition(*token, operand);
                        // The logical operator below supplies the built-in note once.
                        if (!expr.condition.ref) test.documentation.clear();
                        append(value, test);
                    }
                    if (!testOperator.ambiguous && !lhs.condition.ambiguous && !expressions[right->index].condition.ambiguous)
                        operatorUse(*token, testOperator);
                    builtin("bool bool:op" + op + "(self, bool other)");
                }
                else if (right) {
                    auto binary = [&](std::string_view name) {
                        builtin(returns + " " + owner + ":op" + std::string(name) + "(self, " + other + " other)");
                    };
                    if (!entry) binary(op);
                    if (inclusive) binary("==");
                }
                else
                    builtin(returns + " " + owner + ":op" + op + (op == "++" || op == "--" ? "(self!)" : "(self)"));
            }
            if (!value.code.empty()) result.hovers.insert_or_assign(token->begin, std::move(value));
        }
    };
} // namespace AOO::LSP