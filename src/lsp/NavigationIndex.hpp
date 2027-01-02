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

#include "ResolvedNavigation.hpp"
#include "DefaultHovers.hpp"
#include "ExpressionHovers.hpp"
#include "HoverBuilder.hpp"
#include "Navigation.hpp"
#include "SourceLocations.hpp"

namespace AOO::LSP {
    struct NavigationIndex : ResolvedNavigation {
        inline NavigationIndex(const Declarations& declarations, SourceLocations& locations, const Boot::AnalysisSession::Syntax& syntax, bool markdown, unsigned pointerBits) :
            ResolvedNavigation(declarations, locations, syntax, markdown),
            hover(declarations, locations, result, pointerBits),
            expressions(ast.exprs.size()) {}

    protected:
        HoverBuilder hover;
        ExpressionHovers details{hover, ast};
        std::map<std::size_t, Entry> payloads;
        std::vector<std::vector<Frontend::SourceRange>> operatorHoverGroups;

        struct Target {
            std::optional<Frontend::DeclarationRef> ref{};
            bool ambiguous = false;
            std::vector<Frontend::DeclarationRef> definitions;
            inline void record(std::optional<Frontend::DeclarationRef> value) {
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
            Frontend::SemanticTypeID type{};
            Frontend::SemanticTypeID trait{};
            Target target, requirement, definitionTarget;
            bool definitionError = false;
            std::string_view builtin{};
            const Entry* resolved = nullptr;
            Target condition, equality;
            bool comparisonReversed = false, equalityReversed = false;
            Frontend::ValueCategory category = Frontend::ValueCategory::Unknown;
            bool mutableClosure = false;
            std::vector<HoverBuilder::Call> calls, conditionCalls, equalityCalls;
            Frontend::SemanticTypeID converted{};
        };

        std::vector<Expression> expressions;
        struct IterationFact {
            const Frontend::TypedExpression* operand;
            Frontend::SemanticTypeID iterator;
            bool pack;
        };
        struct IterationFacts {
            std::optional<IterationFact> file, declared;
            std::vector<std::pair<ExpressionHovers::Instance, IterationFact>> instances;
        };
        std::map<std::size_t, IterationFacts> iterations;
        std::map<std::size_t, Frontend::SemanticTypeID> bindings;
        struct PendingHover {
            Frontend::SourceRange at;
            const Entry* entry;
            Frontend::SemanticTypeID type;
            std::optional<Frontend::ExprID> reference;
        };
        std::vector<PendingHover> pending;
        using DeclaredContext = std::pair<Frontend::FileID, Frontend::TypeOrExpr>;
        std::map<std::size_t, DeclaredContext> contextualTypes;
        std::set<std::size_t> potentialVoidMarkers;
        struct ShortPattern {
            Frontend::ExprID subject;
            Target checked, defined;
            std::vector<std::pair<ExpressionHovers::Instance, Frontend::DeclarationRef>> instances;
        };
        std::map<std::size_t, ShortPattern> shortPatternNames;

        // Navigation can only follow a common target. Hover keeps the individual
        // checked bindings and calls as well, including disagreeing instances.
        static inline void merge(Frontend::SemanticTypeID& slot, Frontend::SemanticTypeID value) {
            if (value.index <= Frontend::TypeTable::inferred.index) return;
            if (slot == Frontend::TypeTable::deferred) slot = value;
            else if (slot != value) slot = Frontend::TypeTable::error;
        }

        inline void recordIteration(Frontend::ExprID operand, Frontend::SemanticTypeID iterator, bool pack,
            ExpressionHovers::Instance caller, const Frontend::TypedExpansion* frame, bool symbolic) {
            const Frontend::TypedExpression* value = nullptr;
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

        inline void recordLoopIterations(const std::map<std::size_t, Frontend::TypedStatement>& statements,
            ExpressionHovers::Instance caller = nullptr, const Frontend::TypedExpansion* frame = nullptr, bool symbolic = false) {
            for (const auto& [i, statement] : statements) {
                const auto* loop = std::get_if<Frontend::ForStmt>(&ast.stmts[i].syntax);
                if (!loop || !loop->head) continue;
                if (const auto* head = std::get_if<Frontend::IteratorFor>(&*loop->head))
                    recordIteration(head->iterable, statement.iterator.value_or(Frontend::TypeTable::deferred), statement.packIterations.has_value(), caller, frame, symbolic);
            }
        }

        inline void types() {
            shortPatterns(ast, [&](auto callee, auto subject, auto) { shortPatternNames.try_emplace(callee.index, subject); });
            auto recordPatterns = [&](const Frontend::TypedExpression& value, bool definition, ExpressionHovers::Instance caller = nullptr) {
                // Pattern selections are recorded on the match or unwrap.
                for (const auto& pattern : value.patterns) {
                    if (!pattern.variant) continue;
                    const auto* operand = std::get_if<Frontend::OperandPattern>(&ast.patterns[pattern.pattern.index].syntax);
                    if (!operand) continue;
                    const auto outer = details.ungroup(operand->expression);
                    const auto* call = std::get_if<Frontend::CallExpr>(&ast.exprs[outer.index].syntax);
                    const auto id = call ? call->callee : operand->expression;
                    if (const auto name = shortPatternNames.find(id.index); name != shortPatternNames.end()) {
                        auto& selection = definition ? name->second.defined : name->second.checked;
                        selection.record(pattern.variant);
                        if (caller) name->second.instances.emplace_back(caller, *pattern.variant);
                    }
                    if (!definition) {
                        // Keep the existing expression route for paths and handles.
                        const auto* direct = std::get_if<Frontend::CallExpr>(&ast.exprs[operand->expression.index].syntax);
                        expressions[(direct ? direct->callee : operand->expression).index].target.record(pattern.variant);
                        if (pattern.binding) merge(bindings[pattern.binding->begin], pattern.payload);
                    }
                }
            };
            auto bind = [&](const auto& entries) {
                for (const auto& entry : entries)
                    if (entry.site.file == ast.file) merge(bindings[entry.site.begin], entry.type);
            };
            auto record = [&](std::size_t i, const Frontend::TypedExpression& value, const Frontend::FunctionInstance* caller = nullptr, const Frontend::TypedExpansion* frame = nullptr) {
                auto& slot = expressions[i];
                if (caller) details.instances[i].emplace_back(caller, &value);
                merge(slot.type, value.type);
                const auto& callable = session.types.table[session.types.table.valueType(value.type)];
                slot.mutableClosure |= callable.form == Frontend::TypeForm::Closure
                    && std::ranges::any_of(callable.captures, [&](auto id) { return session.types.table[id].form == Frontend::TypeForm::Mutable; });
                merge(slot.converted, value.conversions.empty() ? value.type : value.conversions.back().target);
                slot.condition.record(value.condition);
                slot.equality.record(value.equalityOperator);
                if (value.target) slot.comparisonReversed = value.comparisonReversed;
                if (value.equalityOperator) slot.equalityReversed = value.equalityReversed;
                if (const auto* iteration = std::get_if<Frontend::IterationExpr>(&ast.exprs[i].syntax))
                    recordIteration(iteration->operand, value.type, false, caller, frame, false);
                if (value.category != Frontend::ValueCategory::Unknown) slot.category = value.category;
                if (value.instance) slot.calls.push_back({&session.types.instances.at(*value.instance), caller, &value.comptimeSpelling});
                if (value.constantInstance) slot.calls.push_back({&session.types.instances.at(*value.constantInstance), caller});
                if (value.conditionInstance) slot.conditionCalls.push_back({&session.types.instances.at(*value.conditionInstance), caller});
                if (value.equalityInstance) slot.equalityCalls.push_back({&session.types.instances.at(*value.equalityInstance), caller});
                if (value.trait) merge(slot.trait, *value.trait);
                slot.target.record(value.target);
                slot.requirement.record(value.traitDeclaration);
                recordPatterns(value, false, caller);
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
                auto shortVariant = [&](std::size_t i, const Frontend::TypedExpression& value) {
                    if (!value.target || value.provisionalIndex || !std::holds_alternative<Frontend::NameExpr>(ast.exprs[i].syntax)) return;
                    const auto* use = declarations.primary(ast.file, Frontend::ExprID{i});
                    if (use && use->target.status == Frontend::NameStatus::None && declarations.find(*value.target, true))
                        expressions[i].definitionTarget.record(value.target);
                };
                for (auto id : definitions.bodies) {
                    const auto& body = definitions.types.instances[id];
                    if (body.source.file != ast.file) continue;
                    recordLoopIterations(body.statements, &body, nullptr, true);
                    for (const auto& [i, value] : body.expressions) {
                        if (const auto* iteration = std::get_if<Frontend::IterationExpr>(&ast.exprs[i].syntax))
                            recordIteration(iteration->operand, value.type, false, &body, nullptr, true);
                        details.definitionFacts[i] = &value;
                        if (value.type == Frontend::TypeTable::error) {
                            expressions[i].definitionError = true;
                            // Payload checking can fail after the variant has been selected.
                            shortVariant(i, value);
                        } else if (!value.provisionalIndex) expressions[i].definitionTarget.record(value.target);
                        recordPatterns(value, true);
                        if (!value.symbolicArguments.empty()) details.symbolicCalls[i] = &value.symbolicArguments;
                    }
                    for (const auto& [path, expansion] : body.expansions) for (const auto& [i, value] : expansion.expressions) {
                        shortVariant(i, value);
                        recordPatterns(value, true);
                    }
                }
            }
            for (const auto& node : ast.exprs) {
                if (const auto* match = std::get_if<Frontend::MatchExpr>(&node.syntax)) payloadBindings(match->scrutinee, match->body);
                if (const auto* unwrap = std::get_if<Frontend::UnwrapExpr>(&node.syntax); unwrap && unwrap->handler.match)
                    payloadBindings(unwrap->operand, *unwrap->handler.match);
            }
            initializerTypes();
        }

        inline std::map<Frontend::NodeID, Frontend::CSTKind> documentHighlightRoles() const {
            using K = Frontend::CSTKind;
            std::map<Frontend::NodeID, Frontend::CSTKind> roles;
            for (const auto& type : ast.types) {
                if (std::holds_alternative<Frontend::ArrayType>(type.syntax)) roles[type.origin] = K::ArrayType;
                else if (std::holds_alternative<Frontend::SliceType>(type.syntax)) roles[type.origin] = K::SliceType;
                else if (const auto* qual = std::get_if<Frontend::QualifierType>(&type.syntax); qual && session.names.text(qual->qualifier) == "!")
                    roles[type.origin] = K::MutableType;
                else if (const auto* trait = std::get_if<Frontend::TraitCombinationType>(&type.syntax))
                    roles[type.origin] = session.names.text(trait->operation) == "|" ? K::TraitUnion : K::TraitIntersection;
            }
            // The parser also represents void in Cell<void> and T == void as a literal.
            const auto typeLiterals = [&](const Frontend::ProgramTypes& types) {
                if (auto file = types.files.find(ast.file); file != types.files.end())
                    for (auto i : file->second.typeLiterals) roles[ast.exprs[i].origin] = K::BuiltinType;
            };
            typeLiterals(session.types);
            if (session.genericDefinitions) typeLiterals(session.genericDefinitions->types);
            for (const auto& node : ast.exprs) {
                const auto* index = std::get_if<Frontend::IndexExpr>(&node.syntax);
                if (index && !index->slice && typeOperand(index->operand, true) && !details.wholeTypePack(index->operand))
                    roles[node.origin] = K::ArrayType;
            }
            return roles;
        }

        inline void initializerTypes() {
            const auto context = [&](this const auto& supply, Frontend::ExprID id, Frontend::FileID file, Frontend::TypeOrExpr type) -> void {
                id = details.ungroup(id);
                const auto& syntax = ast.exprs[id.index].syntax;
                const auto arm = [&](Frontend::BodySyntax body, const std::optional<Frontend::SpelledName>& label) {
                    if (const auto* value = std::get_if<Frontend::ExprID>(&body)) supply(*value, file, type);
                    else if (const auto* block = std::get_if<Frontend::BlockStmt>(&ast.stmts[std::get<Frontend::StmtID>(body).index].syntax))
                        for (auto statement : block->statements)
                            if (const auto* exit = std::get_if<Frontend::BreakStmt>(&ast.stmts[statement.index].syntax); exit && exit->value
                                && (!exit->label || (label && label->symbol == exit->label->symbol))) supply(*exit->value, file, type);
                };
                if (const auto* branch = std::get_if<Frontend::IfExpr>(&syntax)) {
                    arm(branch->thenBranch, branch->label);
                    arm(branch->otherwise, branch->label);
                } else if (const auto* match = std::get_if<Frontend::MatchExpr>(&syntax)) {
                    for (const auto& item : match->body.arms) arm(item.body, match->label);
                } else if (const auto* initializer = std::get_if<Frontend::InitializerExpr>(&syntax)) {
                    if (!contextualTypes.try_emplace(id.index, file, type).second) return;
                    for (const auto& item : initializer->items) if (item.field && item.value) {
                        const auto* field = declaredMember(file, type, item.field->symbol, {}, true);
                        if (field && field->kind == Kind::Property && field->type && !field->fieldPack)
                            supply(*item.value, field->name.file, *field->type);
                    }
                } else if (const auto* call = std::get_if<Frontend::CallExpr>(&syntax)) {
                    const auto callee = details.ungroup(call->callee);
                    if (std::holds_alternative<Frontend::NameExpr>(ast.exprs[callee.index].syntax)) supply(callee, file, type);
                } else if (std::holds_alternative<Frontend::NameExpr>(syntax)) contextualTypes.try_emplace(id.index, file, type);
            };
            const auto constructor = [&](Frontend::ExprID id, Frontend::TypeOrExpr type) {
                if (const auto* expected = std::get_if<Frontend::TypeID>(&type)) details.expected.emplace(id.index, *expected);
                context(id, ast.file, type);
            };
            // A bare initializer can get its type from a return even before
            // there is a checked instance. Assign nested lambda returns first.
            std::map<std::size_t, Frontend::ExprID> returns;
            for (const auto& node : ast.stmts) {
                if (const auto* branch = std::get_if<Frontend::IfStmt>(&node.syntax); branch && branch->head.name) {
                    details.initializers.emplace(branch->head.name->at.source.begin, branch->head.condition);
                    details.conditionalBindings.insert(branch->head.name->at.source.begin);
                }
                if (const auto* stmt = std::get_if<Frontend::ReturnStmt>(&node.syntax); stmt && stmt->value)
                    returns.emplace(node.source.begin, *stmt->value);
                if (const auto* stmt = std::get_if<Frontend::ExpressionBodyStmt>(&node.syntax)) returns.emplace(node.source.begin, stmt->expression);
            }
            auto body = [&](Frontend::StmtID id, Frontend::TypeID type) {
                const auto at = ast.stmts[id.index].source;
                auto it = returns.lower_bound(at.begin);
                while (it != returns.end() && it->first < at.end) {
                    constructor(it->second, type);
                    it = returns.erase(it);
                }
            };
            for (const auto& node : ast.exprs) {
                if (const auto* call = std::get_if<Frontend::CallExpr>(&node.syntax)) {
                    details.calls.emplace(details.ungroup(call->callee).index, call);
                    for (const auto& arg : call->arguments.items)
                        if (arg.value) potentialVoidMarkers.insert(details.ungroup(*arg.value).index);
                }
                if (const auto* match = std::get_if<Frontend::MatchExpr>(&node.syntax))
                    potentialVoidMarkers.insert(details.ungroup(match->scrutinee).index);
                if (const auto* construct = std::get_if<Frontend::ConstructionExpr>(&node.syntax))
                    constructor(construct->initializer, construct->constructor);
                if (const auto* branch = std::get_if<Frontend::IfExpr>(&node.syntax); branch && branch->head.name) {
                    details.initializers.emplace(branch->head.name->at.source.begin, branch->head.condition);
                    details.conditionalBindings.insert(branch->head.name->at.source.begin);
                }
                if (const auto* lambda = std::get_if<Frontend::LambdaExpr>(&node.syntax)) {
                    if (const auto* stmt = std::get_if<Frontend::StmtID>(&lambda->body)) body(*stmt, lambda->result);
                    else constructor(std::get<Frontend::ExprID>(lambda->body), lambda->result);
                }
            }
            for (const auto& node : ast.decls) {
                if (const auto* vars = std::get_if<Frontend::VariableDecl>(&node.syntax)) {
                    for (const auto& var : vars->declarators) {
                        if (var.name) details.initializers.emplace(var.name->at.source.begin, var.initializer);
                        constructor(var.initializer, vars->type);
                    }
                }
                if (const auto* fn = std::get_if<Frontend::FunctionDecl>(&node.syntax)) {
                    if (fn->body) body(*fn->body, fn->result);
                    if (fn->contracts) contracts(*fn);
                }
                if (const auto* op = std::get_if<Frontend::OperatorDecl>(&node.syntax); op && op->body && op->result) body(*op->body, *op->result);
            }
        }

        inline void addDefinitions(Frontend::SourceRange at, Kind kind, const Target& target) {
            if (target.ref) {
                if (const auto* entry = expressionTarget(*target.ref)) addItem(at, *entry);
                return;
            }
            if (target.definitions.empty()) return;
            std::set<Frontend::SourceRange> sites;
            for (auto ref : target.definitions)
                if (const auto* entry = expressionTarget(ref))
                    if (session.sources.file(entry->name.file).path() != "<literal-code>" || locations.primary.starts_with("untitled:"))
                        sites.insert(entry->name);
            addDefinitionSites(at, kind, sites);
        }

        inline void addDefinitionSites(Frontend::SourceRange at, Kind kind, const std::set<Frontend::SourceRange>& sites) {
            Navigation::Item item{at, kind};
            for (auto site : sites) {
                if (declarations.compilerProvided(site.file)) continue;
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
            inline void classify(std::string documentation, Kind category, bool builtin, bool mutableReceiver) {
                if (!docs) docs = std::move(documentation);
                else if (*docs != documentation) docs->clear();
                if (!kind) kind = category;
                else sharedKind &= *kind == category;
                modified |= mutableReceiver;
                builtinOnly &= builtin;
                hasBuiltin |= builtin;
            }
            inline void add(ExpressionHovers::Instance instance, std::string signature, std::string documentation,
                Kind category, std::optional<Frontend::DeclarationRef> target = {}, bool mutableReceiver = false) {
                classify(std::move(documentation), category, !target, mutableReceiver);
                targets.record(target);
                rows.add({}, std::move(signature), instance);
            }
        };

        inline bool observed(Frontend::SourceRange at, const ObservedHover& value, Kind fallback) {
            if (!value.kind) return false;
            addDefinitions(at, value.sharedKind ? *value.kind : fallback, value.targets);
            observedHover(at, value);
            return true;
        }

        inline void observedHover(Frontend::SourceRange at, const ObservedHover& value) {
            if (value.sharedKind) result.highlights.insert_or_assign(at.begin,
                Navigation::Highlight{at, *value.kind, false, value.modified, false, value.builtinOnly});
            else if (value.modified) {
                if (const auto found = result.highlights.find(at.begin); found != result.highlights.end()) found->second.modified = true;
            }
            auto text = hover.format(value.rows);
            if (!text.empty()) result.hovers.insert_or_assign(at.begin, Navigation::Hover{at, std::move(text), value.docs.value_or("")});
        }

        inline bool observedMember(Frontend::SourceRange at, Frontend::ExprID id, const Frontend::MemberExpr* access, bool publish = true) {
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
            else if (const auto* path = std::get_if<Frontend::PathExpr>(&ast.exprs[id.index].syntax)) {
                const auto base = declarations.text(source(path->base));
                if (base == "f32" || base == "f64") return false;
            }
            ObservedHover candidates;
            for (const auto& [instance, value] : details.instances[id.index]) {
                if (value->type == Frontend::TypeTable::error) continue;
                if (const auto* entry = value->target ? expressionTarget(*value->target) : nullptr) {
                    const bool modified = entry->runtime && !entry->runtime->items.empty() && entry->runtime->items.front().mutableReceiver;
                    candidates.add(instance, hover.signature(*entry, value->type), hover.documentation(entry->documentation.value_or(entry->name)),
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
                    if (access->dereference && table[id].form == Frontend::TypeForm::Pointer) id = table.valueType(table[id].parts.front());
                    owner = hover.spelling(id);
                }
                else if (name == "fromBits" || !method) owner = returns;
                else if (name == "toBits" && type.parts.size() > 1) owner = hover.spelling(type.parts.back());
                if (owner.empty() || returns.empty()) continue;
                auto signature = (method ? "" : "(field) ") + returns + " " + owner + ":" + std::string(name);
                if (method) signature += name == "fromBits" ? "(" + hover.spelling(type.parts.back()) + " bits)" : "(self)";
                candidates.add(instance, std::move(signature), method ? "Built-in method." : "Built-in field.", method ? Kind::Method : Kind::Property);
            }
            if (!publish) return candidates.kind.has_value();
            if (const auto alias = details.memberAlias(id)) hover.addAlias(candidates.rows, *alias);
            if (!observed(at, candidates, Kind::Property)) return false;
            if (candidates.builtinOnly || candidates.hasBuiltin)
                result.referenceSites.try_emplace(at.begin, Navigation::ReferenceSite{at, {}});
            else for (auto ref : candidates.targets.definitions)
                if (const auto* entry = expressionTarget(ref)) referenceTarget(at, entry->name);
            return true;
        }

        inline void insert(Frontend::SourceRange at, const Entry& entry, Frontend::SemanticTypeID type, bool declaration = false, const std::vector<HoverBuilder::Call>& calls = {},
            std::optional<Frontend::ExprID> ref = {}, std::optional<Frontend::SourceRange> hoverAt = {}) {
            if (!addItem(at, entry, declaration)) return;
            if (entry.compilerVariant) {
                referenceTarget(at, entry.name);
                result.highlights.emplace(at.begin, Navigation::Highlight{at, entry.kind});
                result.hovers.try_emplace(at.begin, Navigation::Hover{at, entry.signature});
                return;
            }
            if (entry.topLevel || entry.implementationParameter || entry.kind == Kind::EnumMember)
                referenceTarget(at, entry.name, entry.topLevel);
            else result.referenceBindings.try_emplace(at.begin, Navigation::ReferenceSite{at, {entry.name}});
            auto pattern = payloads.find(entry.name.begin);
            const auto& actual = entry.name.file == ast.file && pattern != payloads.end() ? pattern->second : entry;
            result.highlights.emplace(at.begin, Navigation::Highlight{at, actual.kind, actual.view, false, declaration});
            const auto hoverRange = hoverAt.value_or(at);
            if (ref || (declaration && actual.type && actual.name.file == ast.file && details.initializers.contains(actual.name.begin)))
                pending.push_back({hoverRange, &actual, type, ref});
            else result.hovers.try_emplace(hoverRange.begin, hover.describe(hoverRange, actual, type, calls));
        }

        inline void builtin(Frontend::SourceRange at, Kind kind, std::string code, std::string documentation = {}) {
            result.items.try_emplace(at.begin, Navigation::Item{at, kind});
            result.highlights.try_emplace(at.begin, Navigation::Highlight{at, kind, false, false, false, true});
            result.hovers.try_emplace(at.begin, Navigation::Hover{at, std::move(code), std::move(documentation)});
        }

        inline void aliases(const Frontend::SymbolTable<Frontend::ModuleBinding>& targets, const Frontend::SymbolTable<Frontend::SourceRange>& sites) {
            visitAliases(targets, sites, [&](Frontend::SourceRange at, const auto& binding) {
                if (const auto* entry = declarations.find(binding)) insert(at, *entry, {}, true);
                else if (const auto* keyword = std::get_if<Frontend::CKeywordType>(&binding)) cType(at, *keyword);
            });
        }

        inline const Entry* expressionTarget(Frontend::DeclarationRef ref) const {
            const auto* variant = declarations.find(ref, true);
            return variant ? variant : declarations.find(ref);
        }

        inline const Entry* member(Site owner, Frontend::Symbol name, bool trait = false) const {
            const auto& tables = trait ? declarations.traits : session.index->members;
            const auto table = tables.find(owner);
            if (table == tables.end()) return nullptr;
            const auto it = table->second.names.find(name);
            return it == table->second.names.end() ? nullptr : declarations.find(it->second);
        }

        inline const Entry* selfMember(Frontend::SourceRange receiver, Frontend::Symbol name) const {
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
        inline const Entry* declaredMember(Frontend::FileID file, Frontend::TypeOrExpr base, Frontend::Symbol name,
            std::set<Site> aliases = {}, bool valueContext = false) const {
            const auto& tree = session.index->files.at(file)->ast;
            if (const auto* type = std::get_if<Frontend::TypeID>(&base)) {
                const auto& syntax = tree.types[type->index].syntax;
                if (const auto* qualifier = std::get_if<Frontend::QualifierType>(&syntax)) {
                    if (valueContext && session.names.text(qualifier->qualifier) != "!") return nullptr;
                    return declaredMember(file, qualifier->type, name, std::move(aliases), valueContext);
                }
                if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) return declaredMember(file, group->type, name, std::move(aliases), valueContext);
                if (const auto* of = std::get_if<Frontend::TypeOf>(&syntax)) return declaredMember(file, of->expression, name, std::move(aliases), valueContext);
                if (const auto* combination = std::get_if<Frontend::TraitCombinationType>(&syntax)) {
                    if (valueContext) return nullptr;
                    const auto* left = declaredMember(file, combination->left, name, aliases);
                    const auto* right = declaredMember(file, combination->right, name, std::move(aliases));
                    if (left && right && left != right) return nullptr;
                    return left ? left : right;
                }
            }
            const auto* use = declarations.primary(file, base);
            if (!use) return nullptr;
            const auto& target = use->target;
            if (target.kind == "receiver" && target.binding) return valueContext ? nullptr : selfMember(*target.binding, name);
            if (target.kind == "comptime-parameter") {
                if (valueContext) return nullptr;
                const auto* param = declarations.find(target);
                if (param && param->kind == Kind::TypeParameter && param->type)
                    return declaredMember(param->name.file, *param->type, name, std::move(aliases));
            }
            if (!target.identity) return nullptr;
            const auto* ref = std::get_if<Frontend::DeclarationRef>(&*target.identity);
            if (!ref) return nullptr;
            const Site owner{ref->file, ref->declaration.index};
            const auto& decl = session.index->files.at(ref->file)->ast.decls[ref->declaration.index].syntax;
            if (const auto* alias = std::get_if<Frontend::AliasDecl>(&decl)) {
                if (!aliases.insert(owner).second) return nullptr;
                return declaredMember(ref->file, alias->target, name, std::move(aliases), valueContext);
            }
            if (valueContext && !std::holds_alternative<Frontend::TypeDecl>(decl) && !std::holds_alternative<Frontend::EnumDecl>(decl)) return nullptr;
            return member(owner, name, std::holds_alternative<Frontend::TraitDecl>(decl));
        }

        inline const Entry* contextualMember(Frontend::ExprID id, Frontend::Symbol name) const {
            const auto context = contextualTypes.find(id.index);
            if (context == contextualTypes.end()) return nullptr;
            const auto& [file, type] = context->second;
            return declaredMember(file, type, name, {}, true);
        }

        inline const Entry* receiverMember(Frontend::ExprID base, Frontend::Symbol name) const {
            for (;;) {
                const auto& syntax = ast.exprs[base.index].syntax;
                if (const auto* group = std::get_if<Frontend::GroupExpr>(&syntax)) {
                    base = group->expression;
                    continue;
                }
                if (const auto* op = std::get_if<Frontend::PostfixExpr>(&syntax); op && session.names.text(op->operation) == "??") {
                    base = op->operand;
                    continue;
                }
                if (const auto* unwrap = std::get_if<Frontend::UnwrapExpr>(&syntax)) {
                    base = unwrap->operand;
                    continue;
                }
                if (const auto* query = std::get_if<Frontend::TraitQueryExpr>(&syntax))
                    return declaredMember(ast.file, query->trait, name);
                const auto* use = declarations.primary(ast.file, base);
                if (!use) return nullptr;
                if (use->target.kind == "receiver" && use->target.binding) return selfMember(*use->target.binding, name);
                const auto* entry = details.resolved[base.index];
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
        inline const Entry* declaredTraitPath(const Frontend::PathExpr& path) const {
            auto file = ast.file;
            auto base = path.base;
            std::set<Site> aliases;
            for (;;) {
                const auto& tree = session.index->files.at(file)->ast;
                if (const auto* expr = std::get_if<Frontend::ExprID>(&base)) {
                    const auto& syntax = tree.exprs[expr->index].syntax;
                    if (const auto* group = std::get_if<Frontend::GroupExpr>(&syntax)) { base = group->expression; continue; }
                    if (const auto* wrapped = std::get_if<Frontend::TypeOperandExpr>(&syntax)) { base = wrapped->type; continue; }
                }
                else if (const auto* group = std::get_if<Frontend::GroupType>(&tree.types[std::get<Frontend::TypeID>(base).index].syntax)) {
                    base = group->type;
                    continue;
                }
                const auto* use = declarations.primary(file, base);
                if (!use || !use->target.identity) return nullptr;
                const auto* ref = std::get_if<Frontend::DeclarationRef>(&*use->target.identity);
                if (!ref) return nullptr;
                const Site site{ref->file, ref->declaration.index};
                const auto& target = session.index->files.at(ref->file)->ast;
                const auto& syntax = target.decls[ref->declaration.index].syntax;
                if (const auto* alias = std::get_if<Frontend::AliasDecl>(&syntax)) {
                    if (!alias->trait || !aliases.insert(site).second) return nullptr;
                    file = ref->file;
                    base = alias->target;
                    continue;
                }
                if (!std::holds_alternative<Frontend::TraitDecl>(syntax)) return nullptr;
                if (path.segment.name) {
                    const auto* entry = member(site, path.segment.name->symbol, true);
                    return entry && entry->kind == Kind::Method ? entry : nullptr;
                }
                if (!path.segment.operation || !path.segment.operation->spelling) return nullptr;
                const Entry* entry = nullptr;
                const auto found = declarations.traits.find(site);
                if (found == declarations.traits.end()) return nullptr;
                for (auto candidate : found->second.operators) {
                    const auto& op = std::get<Frontend::OperatorDecl>(target.decls[candidate.declaration.index].syntax);
                    if (op.operation.spelling != path.segment.operation->spelling) continue;
                    if (entry) return nullptr;
                    entry = declarations.find(candidate);
                }
                return entry;
            }
        }

        inline void payloadBindings(Frontend::ExprID subject, const Frontend::MatchBody& body) {
            while (const auto* group = std::get_if<Frontend::GroupExpr>(&ast.exprs[subject.index].syntax)) subject = group->expression;
            const auto& syntax = ast.exprs[subject.index].syntax;
            const auto* prefix = std::get_if<Frontend::PrefixExpr>(&syntax);
            const auto* postfix = std::get_if<Frontend::PostfixExpr>(&syntax);
            const bool mut = postfix && session.names.text(postfix->operation) == "!";
            const bool consume = !mut && ((prefix && session.names.text(prefix->operation) == "~") || expressions[subject.index].category == Frontend::ValueCategory::Prvalue || std::holds_alternative<Frontend::CallExpr>(syntax));
            for (const auto& arm : body.arms) {
                if (arm.patterns.empty()) continue;
                const auto* pattern = std::get_if<Frontend::OperandPattern>(&ast.patterns[arm.patterns.front().index].syntax);
                if (!pattern) continue;
                const auto* call = std::get_if<Frontend::CallExpr>(&ast.exprs[pattern->expression.index].syntax);
                if (!call || call->arguments.items.size() != 1 || !call->arguments.items.front().value) continue;
                const auto* value = std::get_if<Frontend::NameExpr>(&ast.exprs[call->arguments.items.front().value->index].syntax);
                if (!value || !value->name) continue;
                const auto at = value->name->at.source;
                std::string label = consume ? "(local) auto " : mut ? "(view) auto! " :
                                                                      "(view) auto ";
                auto& entry = payloads.emplace(at.begin, Entry{at, mut ? Kind::Mutable : Kind::Constant, label + declarations.text(at)}).first->second;
                entry.inferred = true;
                entry.view = !consume;
            }
        }

        inline void contracts(const Frontend::FunctionDecl& fn) {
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

        inline void cType(Frontend::SourceRange at, Frontend::CKeywordType keyword) {
            const auto local = declarations.text(at);
            auto prefix = std::string{};
            if (auto found = hover.visibleBindings.find(at.begin); found != hover.visibleBindings.end()) {
                const auto& binding = found->second;
                prefix = binding.alias ? "(alias = " + binding.original + ") " : "import ";
            }
            auto native = std::string(keyword.name);
            std::ranges::replace(native, '_', ' ');
            builtin(at, Kind::Type, prefix + local + " = " + std::string(keyword.primitive));
            result.hovers.at(at.begin).prototype = "(C) " + native;
        }

        inline Frontend::SourceRange source(Frontend::TypeOrExpr id) const {
            if (auto type = std::get_if<Frontend::TypeID>(&id)) return ast.types[type->index].source;
            return ast.exprs[std::get<Frontend::ExprID>(id).index].source;
        }

        inline bool ownsIndex(Frontend::ExprID id, const Frontend::IndexExpr& index) {
            auto mutableIndex = [&](Frontend::DeclarationRef ref) {
                const auto* op = declarations.find(ref);
                return op && op->runtime && !op->runtime->items.empty() && op->runtime->items.front().mutableReceiver && declarations.text(op->name) == "op[]!";
            };
            const auto& target = expressions[id.index].target;
            if (target.ref) return mutableIndex(*target.ref);
            if (target.ambiguous) return false;
            const auto& table = session.types.table;
            const auto form = table[table.valueType(expressions[index.operand.index].type)].form;
            if (form == Frontend::TypeForm::Array) return true;
            if (form == Frontend::TypeForm::Slice || form == Frontend::TypeForm::Pointer) return false;

            // An uninstantiated body has no selected operator. Only grant
            // storage through a declared array or a known self! subscript.
            const auto type = details.written(index.operand);
            if (type.ends_with(']')) return !type.ends_with("[]");
            const auto* base = details.resolved[details.origin(index.operand).index];
            if (!base || !base->type) return false;
            const auto file = base->name.file;
            const auto& tree = session.index->files.at(file)->ast;
            Frontend::TypeOrExpr owner = *base->type;
            while (const auto* t = std::get_if<Frontend::TypeID>(&owner)) {
                const auto& syntax = tree.types[t->index].syntax;
                if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) owner = group->type;
                else if (const auto* q = std::get_if<Frontend::QualifierType>(&syntax); q && session.names.text(q->qualifier) == "!") owner = q->type;
                else break;
            }
            const auto* use = declarations.primary(file, owner);
            const auto* ref = use && use->target.identity ? std::get_if<Frontend::DeclarationRef>(&*use->target.identity) : nullptr;
            if (!ref) return false;
            const auto it = session.index->members.find({ref->file, ref->declaration.index});
            return it != session.index->members.end() && std::ranges::any_of(it->second.operators, mutableIndex);
        }

        // In comparisons and compile-time arguments the parser keeps T! and
        // x! as postfix expressions until the operand's name is resolved.
        inline bool typeOperand(Frontend::ExprID id, bool throughQualifiers = false) const {
            for (;;) {
                id = details.ungroup(id);
                const auto& syntax = ast.exprs[id.index].syntax;
                if (std::holds_alternative<Frontend::TypeOperandExpr>(syntax)) return true;
                if (const auto* literal = std::get_if<Frontend::LiteralExpr>(&syntax)) return session.names.text(literal->spelling) == "void";
                if (const auto* index = std::get_if<Frontend::IndexExpr>(&syntax); index && !index->slice) id = index->operand;
                else if (const auto* call = std::get_if<Frontend::CallExpr>(&syntax)) id = call->callee;
                else if (const auto* qualifier = std::get_if<Frontend::PostfixExpr>(&syntax);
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

        inline bool directStorage(Frontend::ExprID id) {
            for (;;) {
                id = details.ungroup(id);
                const auto& syntax = ast.exprs[id.index].syntax;
                if (const auto* member = std::get_if<Frontend::MemberExpr>(&syntax)) {
                    if (member->dereference) return false;
                    id = member->operand;
                }
                else if (const auto* index = std::get_if<Frontend::IndexExpr>(&syntax)) {
                    if (!ownsIndex(id, *index)) return false;
                    id = index->operand;
                }
                else return !std::holds_alternative<Frontend::PrefixExpr>(syntax) && !std::holds_alternative<Frontend::CallExpr>(syntax);
            }
        }

        inline void modification(Frontend::ExprID id, bool method = false) {
            const bool mutableClosure = method && expressions[details.ungroup(id).index].mutableClosure;
            // A subscript's arguments do not name the place being assigned.
            for (;;) {
                const auto& syntax = ast.exprs[id.index].syntax;
                if (const auto* group = std::get_if<Frontend::GroupExpr>(&syntax)) id = group->expression;
                else if (const auto* prefix = std::get_if<Frontend::PrefixExpr>(&syntax)) id = prefix->operand;
                else if (const auto* postfix = std::get_if<Frontend::PostfixExpr>(&syntax)) id = postfix->operand;
                else if (const auto* index = std::get_if<Frontend::IndexExpr>(&syntax)) id = index->operand;
                else if (const auto* call = std::get_if<Frontend::CallExpr>(&syntax); call && !method) id = call->callee;
                else break;
            }
            if (method && !mutableClosure) {
                const auto* entry = expressions[id.index].resolved;
                if (!entry || entry->kind != Kind::Method || !entry->runtime) return;
                if (!std::ranges::any_of(entry->runtime->items, [](const Frontend::Parameter& p) { return p.receiver && p.mutableReceiver && !p.transfer; })) return;
            }
            if (const auto* use = declarations.primary(ast.file, id)) {
                auto it = result.highlights.find(use->range.begin);
                if (it != result.highlights.end()) it->second.modified = true;
            }
        }

        inline void operatorColor(const Frontend::OperatorName& op, std::size_t start, std::size_t end, bool declaration) {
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

        inline Frontend::SourceRange operatorHover(const Frontend::OperatorName& op, Frontend::SourceRange keyword) {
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
            std::vector<Frontend::SourceRange> parts{keyword};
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
            const DefaultHovers defaults(hover, ast.file, parsed);
            auto type = [&](Frontend::SourceRange at) { result.highlights.try_emplace(at.begin, Navigation::Highlight{at, Kind::Type}); };
            auto symbol = [&](std::size_t start, std::size_t end, std::string_view word) {
                if (auto at = details.token(start, end, word)) type(*at);
            };
            auto parentheses = [&](Frontend::SourceRange at) {
                if (at.begin >= at.end) return;
                symbol(at.begin, at.begin + 1, "(");
                symbol(at.end - 1, at.end, ")");
            };
            using K = Frontend::CSTKind;
            for (const auto& site : result.symbolSites) {
                const auto& [role, word] = site.group;
                if (word != "auto" && word != "void") continue;
                const bool typeWord = role == K::BuiltinType || (role == K::Destructuring && word == "auto");
                result.highlights.insert_or_assign(site.begin, Navigation::Highlight{site, typeWord ? Kind::Type : Kind::Literal});
                auto describe = [&](std::string code, std::string docs) {
                    result.hovers.insert_or_assign(site.begin, Navigation::Hover{site, std::move(code), std::move(docs)});
                };
                if (role == K::DupDecl) {
                    describe("dup = " + word, word == "auto" ?
                        "Allows implicit duplication of this type." : "Disables duplication of this type.");
                }
                else if (role == K::Destructuring && word == "void")
                    describe("(skip) void", "Skips this field or element without binding, moving or duplicating it.");
                else if (word == "auto" && (role == K::Argument || role == K::ComptimeArgument)) {
                    describe("(default) auto", "Uses the default value of this parameter. A parameter pack uses all its defaults.");
                    defaults.describe(result.hovers.at(site.begin));
                }
                else if (word == "auto" && role == K::PositionalInitializer) {
                    describe("(default) auto", "Uses the default value of each corresponding field.");
                    defaults.describe(result.hovers.at(site.begin));
                }
                else if (typeWord || role == K::ArrayType) {
                    result.hovers.try_emplace(site.begin, Navigation::Hover{site, word, role == K::ArrayType ?
                        "The array length is inferred from context." : hover.builtinTypeWithLayout(word)});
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
                if (std::holds_alternative<Frontend::BuiltinType>(node.syntax)) type(at);
                if (std::holds_alternative<Frontend::GroupType>(node.syntax)) parentheses(at);
                if (const auto* function = std::get_if<Frontend::FunctionType>(&node.syntax))
                    parentheses(function->parameters.at.source);
                if (const auto* trait = std::get_if<Frontend::TraitCombinationType>(&node.syntax))
                    symbol(source(trait->left).end, source(trait->right).begin, session.names.text(trait->operation));
                if (const auto* q = std::get_if<Frontend::QualifierType>(&node.syntax))
                    symbol(source(q->type).end, at.end, session.names.text(q->qualifier));
                if (const auto* iterator = std::get_if<Frontend::IteratorType>(&node.syntax))
                    symbol(source(iterator->yielded).end, source(iterator->returned).begin, "~>");
                if (const auto* range = std::get_if<Frontend::RangeType>(&node.syntax))
                    symbol(source(range->first).end, source(range->last).begin, range->inclusive ? "..=" : "..");
                if (const auto* array = std::get_if<Frontend::ArrayType>(&node.syntax)) {
                    symbol(source(array->element).end, at.end, "[");
                    symbol(array->length ? source(*array->length).end : source(array->element).end, at.end, "]");
                }
                if (const auto* slice = std::get_if<Frontend::SliceType>(&node.syntax)) {
                    symbol(source(slice->element).end, at.end, "[");
                    symbol(source(slice->element).end, at.end, "]");
                }
                if (const auto* closure = std::get_if<Frontend::ClosureType>(&node.syntax)) {
                    const auto end = source(closure->result).begin;
                    symbol(at.begin, end, "[");
                    symbol(closure->captures.empty() ? at.begin : source(closure->captures.back()).end, end, "]");
                    parentheses(closure->parameters.at.source);
                }
            }
            for (const auto& node : ast.decls) {
                if (const auto* dtor = std::get_if<Frontend::DestructorDecl>(&node.syntax); dtor && dtor->receiver) {
                    const auto name = dtor->receiver->at.source;
                    symbol(node.source.begin, name.begin, "~");
                    if (dtor->mutableReceiver) symbol(name.end, node.source.end, "!");
                }
                if (const auto* op = std::get_if<Frontend::OperatorDecl>(&node.syntax))
                    operatorColor(op->operation, node.source.begin, op->parameters.at.source.begin, true);
            }
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& node = ast.exprs[i];
                if (const auto* path = std::get_if<Frontend::PathExpr>(&node.syntax); path && path->segment.operation)
                    operatorColor(*path->segment.operation, source(path->base).end, node.source.end, false);
                if (const auto* assignment = std::get_if<Frontend::AssignmentExpr>(&node.syntax)) modification(assignment->left);
                if (const auto* postfix = std::get_if<Frontend::PostfixExpr>(&node.syntax)) {
                    const auto word = session.names.text(postfix->operation);
                    if (word == "!" && typeOperand(postfix->operand)) symbol(source(postfix->operand).end, node.source.end, word);
                    else if (word == "++" || word == "--" || (word == "!" && directStorage(postfix->operand))) modification(postfix->operand);
                    if (word == "!" && typeOperand(postfix->operand, true)) details.ambiguousTypeConstructors.insert(i);
                }
                if (const auto* index = std::get_if<Frontend::IndexExpr>(&node.syntax); index && !index->slice
                    && typeOperand(index->operand, true) && !details.wholeTypePack(index->operand))
                    details.ambiguousTypeConstructors.insert(i);
                if (const auto* call = std::get_if<Frontend::CallExpr>(&node.syntax)) {
                    modification(call->callee, true);
                    if (typeOperand(call->callee, true) && std::ranges::all_of(call->arguments.items, [&](const Frontend::Argument& arg) {
                        if (!arg.value || arg.name || arg.expansion || arg.useDefault) return false;
                        const auto& argument = ast.exprs[arg.value->index].syntax;
                        const auto* transfer = std::get_if<Frontend::PrefixExpr>(&argument);
                        return typeOperand(transfer && session.names.text(transfer->operation) == "~" ? transfer->operand : *arg.value, true);
                    })) {
                        details.ambiguousTypeConstructors.insert(i);
                        parentheses(call->arguments.at.source);
                    }
                }
            }
            for (const auto& node : ast.exprs)
                if (const auto* group = std::get_if<Frontend::GroupExpr>(&node.syntax)) {
                    const auto inner = details.ungroup(group->expression);
                    if (std::holds_alternative<Frontend::TypeOperandExpr>(ast.exprs[inner.index].syntax)
                        || details.ambiguousTypeConstructors.contains(inner.index)) parentheses(node.source);
                }
        }
    };
} // namespace AOO::LSP