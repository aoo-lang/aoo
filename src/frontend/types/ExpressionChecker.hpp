#pragma once

#include "ExpressionOperands.hpp"
#include "IntegerCoverage.hpp"
#include "syntax/BodyEdits.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct ExpressionChecker : ExpressionOperands<TypeChecker> {
        using ExpressionOperands<TypeChecker>::ExpressionOperands;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        struct BranchChoice {
            std::optional<bool> known;
            bool pending = false;
            bool configured = false;
        };

        struct BranchSource {
            ID pattern = deferred;
            bool reusable = true;
            bool partial = false;
            ID dependency = deferred;
        };
        using DefinitionBranchSite = std::pair<std::size_t, Site>;
        std::map<Site, BranchSource> branchSources;
        std::map<DefinitionBranchSite, BranchSource> definitionBranchSources, editorBranchSources;
        bool replayingDefinitionBranches = false;

        template<typename Infer>
        inline BranchSource editorBranchSource(FileID file, ExprID id, Infer infer) {
            if (!recordingDefinitionBranches || !current || !expansionContext().path.empty()) return infer();
            const DefinitionBranchSite key{currentID, {file, id.index}};
            if (replayingDefinitionBranches && !speculative)
                if (const auto found = editorBranchSources.find(key); found != editorBranchSources.end()) return found->second;
            const auto source = infer();
            editorBranchSources.try_emplace(key, source);
            return source;
        }

        inline ID mergeBranchSources(FileID file, ExprID id, ID a, ID b) {
            std::map<std::tuple<ID, ID, ID>, ID> merged;
            const auto visit = [&](this const auto& merge, ID a, ID b, ID parameter) -> ID {
                if (a == b) return a;
                if (a.index <= inferred.index || b.index <= inferred.index) return deferred;
                const auto& left = result.table[a];
                const auto& right = result.table[b];
                if (left.name == "^") return b;
                if (right.name == "^") return a;
                const auto [entry, fresh] = merged.try_emplace({std::min(a, b), std::max(a, b), parameter}, deferred);
                if (!fresh) return entry->second;
                const bool same = left.form == right.form && left.declaration == right.declaration;
                if (same && left.form == TypeForm::Nominal) {
                    auto shape = left;
                    const auto declarationPattern = ownerPattern(a);
                    const auto& declaration = result.table[declarationPattern];
                    if (left.parts.size() != right.parts.size() || left.parts.size() != declaration.parts.size())
                        return entry->second = declarationPattern;
                    for (std::size_t i = 0; i < shape.parts.size(); ++i)
                        shape.parts[i] = merge(shape.parts[i], right.parts[i], declaration.parts[i]);
                    return entry->second = result.table.intern(std::move(shape));
                }
                if (same && (left.form == TypeForm::Pointer || left.form == TypeForm::Mutable || left.form == TypeForm::Nullable))
                    return entry->second = result.table.wrap(left.form, merge(left.parts.front(), right.parts.front(), deferred));
                if (same && (left.form == TypeForm::Slice || left.form == TypeForm::Array) && left.length == right.length)
                    return entry->second = result.table.wrap(left.form, merge(left.parts.front(), right.parts.front(), deferred), left.length);
                if (parameter != deferred) return entry->second = parameter;
                // This denotes the type that varies with selection. It stays
                // symbolic even when the actual expression has a concrete type.
                const bool match = std::holds_alternative<MatchExpr>(ast(file).exprs[id.index].syntax);
                return entry->second = deferredType({file, id.index, {}, DependentExpression::Kind::BranchType}, match ? "type(match ...)" : "type(if ...)");
            };
            return visit(a, b, deferred);
        }

        inline std::optional<ExprID> branchValue(FileID file, std::optional<SpelledName> label, BodySyntax arm) const {
            if (const auto* expr = std::get_if<ExprID>(&arm)) return *expr;
            const auto& tree = ast(file);
            const auto* block = std::get_if<BlockStmt>(&tree.stmts[std::get<StmtID>(arm).index].syntax);
            if (!block || block->hole || block->statements.size() != 1) return {};
            const auto* exit = std::get_if<BreakStmt>(&tree.stmts[block->statements.front().index].syntax);
            if (!exit || (exit->label && (!label || exit->label->symbol != label->symbol))) return {};
            return exit->value;
        }

        inline ID branchBindingType(const NameUse* name) {
            if (!name || !name->target.binding) return deferred;
            const auto at = *name->target.binding;
            const auto& bindings = lexicalBindings(*name);
            const auto found = bindings.find({at.file, at.begin});
            if (found == bindings.end()) return deferred;
            const auto value = result.table.valueType(found->second);
            const auto& shape = result.table[value];
            return shape.form == TypeForm::ValueArgument || shape.form == TypeForm::ValueParameter ? shape.parts.front() : value;
        }

        inline BranchSource branchExpressionSource(FileID file, ExprID id) {
            id = ungroup(file, id);
            const Site site{file, id.index};
            const bool reusable = expansionContext().path.empty();
            if (checkingDefinitions) {
                const auto key = std::pair{currentID, site};
                if (reusable) if (const auto found = definitionBranchSources.find(key); found != definitionBranchSources.end()) return found->second;
                if (!reusable || !std::holds_alternative<IfExpr>(ast(file).exprs[id.index].syntax))
                    return branchExpressionDeclaration(file, id);
                return editorBranchSource(file, id, [&] {
                    const auto source = branchExpressionDeclaration(file, id);
                    definitionBranchSources.emplace(key, source);
                    return source;
                });
            }
            if (reusable) if (const auto known = branchSources.find(site); known != branchSources.end()) return known->second;
            const auto source = branchExpressionDeclaration(file, id);
            if (reusable && source.reusable && source.pattern.index > inferred.index) branchSources.emplace(site, source);
            return source;
        }

        inline ID branchTypeArgument(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                if (const auto found = global.syntaxTypes.find({file, id->index}); found != global.syntaxTypes.end()) return found->second;
                const auto& syntax = ast(file).types[id->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) return branchTypeArgument(file, group->type);
                if (const auto* builtin = std::get_if<BuiltinType>(&syntax)) return result.table.primitive(interner.text(builtin->spelling));
            } else {
                const auto expr = ungroup(file, std::get<ExprID>(operand));
                if (const auto* wrapped = std::get_if<TypeOperandExpr>(&ast(file).exprs[expr.index].syntax)) return branchTypeArgument(file, wrapped->type);
                operand = expr;
            }
            const auto* name = operandName(file, operand);
            if (!name) return deferred;
            if (name->target.kind == "comptime-parameter") return bindingPattern(name, deferred);
            if (name->target.status == NameStatus::Builtin && name->name) return result.table.primitive(interner.text(*name->name));
            const auto* ref = identity(name);
            if (!ref) return deferred;
            const auto* args = typeArguments(file, operand);
            if (!args) if (const auto found = global.declared.find({ref->file, ref->declaration.index, ref->declarator}); found != global.declared.end())
                return found->second;
            const auto* enumeration = std::get_if<EnumDecl>(&syntaxOf(*ref));
            const auto* structure = std::get_if<TypeDecl>(&syntaxOf(*ref));
            if (!enumeration && !structure) return deferred;
            const auto& spelled = enumeration ? enumeration->name : structure->name;
            if (!spelled) return deferred;
            const auto type = nominal(*ref, *spelled);
            const auto parameters = typeParameters.find(*result.table[type].declaration);
            if (parameters == typeParameters.end()) return type;
            auto shape = result.table[type];
            shape.parts = branchTypeArguments(file, args, parameters->second);
            return result.table.intern(std::move(shape));
        }

        inline std::vector<ID> branchTypeArguments(FileID file, const ComptimeArgumentList* args, const GenericFunction& generic) {
            std::vector<ID> values(generic.parameters.size(), deferred);
            if (!args || args->items.size() != values.size()) return values;
            for (std::size_t i = 0; i < values.size(); ++i) {
                const auto* arg = std::get_if<ComptimeArgument>(&args->items[i]);
                if (!arg || arg->name || arg->expansion || !arg->value) return std::vector<ID>(values.size(), deferred);
                values[i] = branchTypeArgument(file, *arg->value);
            }
            return values;
        }

        inline ID branchSubstitution(ID written, const GenericFunction& generic, const std::vector<ID>& args) {
            std::map<ID, ID> substituted;
            const auto visit = [&](this const auto& apply, ID written) -> ID {
                if (const auto parameter = std::ranges::find(generic.parameters, written); parameter != generic.parameters.end())
                    return args[parameter - generic.parameters.begin()];
                const auto& type = result.table[written];
                if (type.dependentExpression || type.lengthParameter || type.packPatternParameter) return deferred;
                if (type.parts.empty()) return written;
                const auto [entry, fresh] = substituted.try_emplace(written, deferred);
                if (!fresh) return entry->second;
                auto shape = type;
                for (auto& part : shape.parts) part = apply(part);
                return entry->second = result.table.intern(std::move(shape));
            };
            return visit(written);
        }

        inline ID branchMemberDeclaration(const MemberExpr& member, ID receiver, bool call) {
            if (!member.member.name || member.handle) return deferred;
            if (member.dereference) {
                if (result.table[receiver].form != TypeForm::Pointer) return deferred;
                receiver = elementPattern(receiver);
            }
            const auto* members = membersOf(receiver);
            const auto& name = *member.member.name;
            if (!members || !memberVisible(*members, name.symbol, name.at.source)) return deferred;
            const auto target = members->names.find(name.symbol);
            if (target == members->names.end()) return deferred;
            const auto* ref = identityOf(target->second);
            if (!ref) return deferred;
            const auto* field = std::get_if<FieldDecl>(&syntaxOf(*ref));
            const auto* method = std::get_if<FunctionDecl>(&syntaxOf(*ref));
            if (call ? (!method || method->comptimeParameters) : (!field || field->pack)) return deferred;
            auto written = branchTypeArgument(ref->file, call ? method->result : field->type);
            const auto& owner = result.table[receiver];
            if (const auto generic = typeParameters.find(*owner.declaration); generic != typeParameters.end()
                && generic->second.parameters.size() == owner.parts.size())
                written = branchSubstitution(written, generic->second, owner.parts);
            return result.table.valueType(written);
        }

        inline ID deferredBranchUse(FileID file, ExprID id) {
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (std::holds_alternative<NameExpr>(syntax)) return result.table.valueType(bindingPattern(use(file, id), deferred));
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                const auto op = interner.text(prefix->operation);
                if (op == "dup") return expressionPattern(file, prefix->operand);
                if (op == "*") {
                    const auto pattern = expressionPattern(file, prefix->operand);
                    if (result.table[pattern].form == TypeForm::Pointer) return elementPattern(pattern);
                }
            }
            if (const auto* member = std::get_if<MemberExpr>(&syntax))
                return branchMemberDeclaration(*member, expressionPattern(file, member->operand), false);
            return deferred;
        }

        inline ID branchSourceBase(ID source) const {
            for (;;) {
                const auto& type = result.table[source];
                if (type.form != TypeForm::Pointer && type.form != TypeForm::Nullable && type.form != TypeForm::Mutable)
                    return source;
                source = type.parts.front();
            }
        }

        inline std::optional<bool> branchLiteralCondition(FileID file, ExprID id) const {
            if (const auto literal = literalCondition(file, id)) return literal;
            const auto* name = use(file, ungroup(file, id));
            if (!name || name->target.status != NameStatus::Builtin || !name->name) return {};
            const auto word = interner.text(*name->name);
            if (word == "true" || word == "false") return word == "true";
            return {};
        }

        // Read declarations and binding patterns only. In particular, a call's
        // arguments and body are not checked to find its declared result type.
        inline BranchSource branchExpressionDeclaration(FileID file, ExprID id) {
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                if (branch->head.type) return {};
                if (const auto known = branchLiteralCondition(file, branch->head.condition)) {
                    const auto arm = branchValue(file, branch->label, *known ? branch->thenBranch : branch->otherwise);
                    return arm ? branchExpressionSource(file, *arm) : BranchSource{};
                }
                return ifBranchSource(file, id, *branch);
            }
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                const auto op = interner.text(prefix->operation);
                if (op != "dup" && op != "*") return {};
                const auto input = branchExpressionSource(file, prefix->operand);
                if (op == "dup") return input;
                return {result.table[input.pattern].form == TypeForm::Pointer ? elementPattern(input.pattern) : deferred, input.reusable, input.partial};
            }
            const auto* call = std::get_if<CallExpr>(&syntax);
            const auto callee = call ? ungroup(file, call->callee) : id;
            if (const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[callee.index].syntax)) {
                const auto receiver = branchExpressionSource(file, member->operand);
                return {branchMemberDeclaration(*member, receiver.pattern, call != nullptr), receiver.reusable, receiver.partial};
            }
            const auto* name = use(file, callee);
            if (!name) return {};
            auto pattern = deferred;
            if (!call && name->target.binding && std::holds_alternative<NameExpr>(syntax) && name->target.kind != "pack") {
                pattern = bindingPattern(name, branchBindingType(name));
                const auto& written = result.table[pattern];
                if (written.form == TypeForm::ValueParameter) pattern = written.parts.front();
                return {result.table.valueType(pattern), name->target.kind == "parameter" || name->target.kind == "comptime-parameter"};
            }
            if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[callee.index].syntax); path && path->segment.name) {
                const auto* owner = identity(operandName(file, path->base));
                if (owner) if (const auto* enumeration = std::get_if<EnumDecl>(&syntaxOf(*owner)); enumeration && enumeration->name) {
                    const auto nominalType = nominal(*owner, *enumeration->name);
                    const auto* members = membersOf(nominalType);
                    if (members) {
                        const auto item = members->names.find(path->segment.name->symbol);
                        if (item != members->names.end() && item->second.kind == "variant") return {branchTypeArgument(file, path->base)};
                    }
                }
            }
            const auto* ref = identity(name);
            if (!ref) return {};
            if (const auto found = global.declared.find({ref->file, ref->declaration.index, ref->declarator}); found != global.declared.end())
                pattern = found->second;
            if (!call) return {result.table.valueType(pattern)};
            const auto site = Site{ref->file, ref->declaration.index};
            if (const auto found = generics.find(site); found != generics.end() && !owners.contains(site)) {
                const auto& generic = found->second;
                if (generic.signature.index <= inferred.index) return {};
                const auto output = result.table[generic.signature].parts.front();
                const auto args = branchTypeArguments(file, typeArguments(file, callee), generic);
                return {result.table.valueType(branchSubstitution(output, generic, args))};
            }
            const auto form = result.table[pattern].form;
            return {form == TypeForm::Closure || form == TypeForm::Function ? result.table.valueType(result.table[pattern].parts.front()) : deferred};
        }

        inline BranchSource checkedArmSource(FileID file, ExprID id, BodySyntax arm, std::optional<SpelledName> label) {
            // The trial borrows the parent's type graph and expression inputs.
            // Retain only the result's type shape, never its semantic records.
            const auto existing = result.table.size();
            std::map<ID, SemanticType> proof;
            std::vector<std::pair<DefinitionBranchSite, BranchSource>> nested;
            const auto dependencies = [](auto& shape, auto visit) {
                if (shape.runtimePackSource && !visit(*shape.runtimePackSource)) return false;
                if (shape.dependentExpression) {
                    auto& expression = *shape.dependentExpression;
                    if (expression.owner && !visit(*expression.owner)) return false;
                    if (expression.trait && !visit(*expression.trait)) return false;
                    for (auto& [site, bound] : expression.bindings) if (!visit(bound)) return false;
                    for (auto& part : expression.callableExpansions)
                        for (auto& pack : part.packs) if (!visit(pack)) return false;
                    for (auto& selection : expression.runtimeSelections) if (!visit(selection)) return false;
                }
                return true;
            };
            const auto root = checker().checkingTrial([&](Derived& trial) -> ID {
                try {
                    trial.controls.push_back({ControlKind::Value, label, {id}, fixedType(deferred)});
                    const auto value = trial.branchType(file, arm, fixedType(deferred), false).type;
                    if (value == error || std::ranges::any_of(trial.result.diagnostics, [](const Diagnostic& issue) {
                        return issue.severity == DiagnosticSeverity::Error;
                    })) return deferred;
                    auto pattern = deferred;
                    for (auto exit : trial.controls.back().values) {
                        if (trial.result.table[trial.record(file, exit).type].name == "^") continue;
                        const auto written = trial.expressionPattern(file, exit);
                        if (written.index <= inferred.index) continue;
                        const auto next = trial.result.table.valueType(written);
                        pattern = pattern == deferred ? next : trial.mergeBranchSources(file, id, pattern, next);
                    }
                    if (pattern == deferred) pattern = trial.result.table.valueType(value);
                    const auto collect = [&](this const auto& collect, ID type) -> bool {
                        if (type.index < existing || proof.contains(type)) return true;
                        const auto& shape = trial.result.table[type];
                        if (shape.address || shape.function || shape.literalAddress) return false;
                        if (!std::ranges::all_of(shape.parts, collect) || !std::ranges::all_of(shape.captures, collect)) return false;
                        if (shape.lengthParameter && !collect(*shape.lengthParameter)) return false;
                        if (shape.packPatternParameter && !collect(*shape.packPatternParameter)) return false;
                        if (!dependencies(shape, collect)) return false;
                        for (const auto& run : shape.elements.runs) if (!collect(run.second)) return false;
                        proof.emplace(type, shape);
                        return true;
                    };
                    if (!collect(pattern)) return deferred;
                    if (recordingDefinitionBranches && current && expansionContext().path.empty()) {
                        const auto range = bodyRange(file, arm);
                        auto it = trial.editorBranchSources.lower_bound({currentID, {file, 0}});
                        for (; it != trial.editorBranchSources.end() && it->first.first == currentID && it->first.second.first == file; ++it) {
                            const auto& [key, source] = *it;
                            const auto at = ast(file).exprs[key.second.second].source;
                            if (at.begin < range.begin || at.end > range.end || editorBranchSources.contains(key)) continue;
                            if (collect(source.pattern) && collect(source.dependency)) nested.emplace_back(key, source);
                        }
                    }
                    return pattern;
                } catch (const InstantiationLimit&) {
                    return deferred;
                }
            });
            if (root == deferred && nested.empty()) return {};
            std::map<ID, ID> imported;
            const auto translate = [&](ID type) { return type.index < existing ? type : imported.at(type); };
            for (auto& [id, shape] : proof) {
                for (auto& part : shape.parts) part = translate(part);
                for (auto& capture : shape.captures) capture = translate(capture);
                if (shape.lengthParameter) *shape.lengthParameter = translate(*shape.lengthParameter);
                if (shape.packPatternParameter) *shape.packPatternParameter = translate(*shape.packPatternParameter);
                dependencies(shape, [&](ID& part) { part = translate(part); return true; });
                for (auto& run : shape.elements.runs) run.second = translate(run.second);
                imported.emplace(id, result.table.intern(std::move(shape)));
            }
            // Forward sources found in the trial so the editor can record the
            // nested arms without speculatively checking those subtrees again.
            for (auto& [key, source] : nested) {
                source.pattern = translate(source.pattern);
                source.dependency = translate(source.dependency);
                editorBranchSources.try_emplace(key, source);
            }
            return root == deferred ? BranchSource{} : BranchSource{translate(root), false};
        }

        inline BranchSource ifBranchSource(FileID file, ExprID id, const IfExpr& branch) {
            const auto yes = branchValue(file, branch.label, branch.thenBranch);
            const auto no = branchValue(file, branch.label, branch.otherwise);
            const auto source = [&](BodySyntax arm, std::optional<ExprID> value) {
                if (checkingDefinitions) return checkedArmSource(file, id, arm, branch.label);
                return value ? branchExpressionSource(file, *value) : BranchSource{};
            };
            return branchSource(file, id, {{yes, source(branch.thenBranch, yes)}, {no, source(branch.otherwise, no)}});
        }

        inline BranchSource branchSource(FileID file, ExprID id, const std::vector<std::pair<std::optional<ExprID>, BranchSource>>& arms) {
            auto anchor = deferred;
            for (const auto& [expr, source] : arms) {
                if (source.pattern.index <= inferred.index || source.partial) continue;
                anchor = anchor == deferred ? source.pattern : mergeBranchSources(file, id, anchor, source.pattern);
            }
            BranchSource merged;
            for (auto [expr, source] : arms) {
                if (source.pattern == deferred && expr && namedEmptyVariant(file, *expr, anchor)) source.pattern = anchor;
                merged.reusable &= source.reusable;
                merged.partial |= source.partial || source.pattern.index <= inferred.index;
                const auto base = branchSourceBase(source.pattern);
                const auto& shape = result.table[base];
                if (source.dependency != deferred) merged.dependency = source.dependency;
                else if (dependentVariantContext(base) && (!shape.dependentExpression
                    || shape.dependentExpression->kind != DependentExpression::Kind::BranchType)) merged.dependency = source.pattern;
                if (source.pattern.index <= inferred.index) continue;
                merged.pattern = merged.pattern == deferred ? source.pattern : mergeBranchSources(file, id, merged.pattern, source.pattern);
            }
            return merged;
        }

        inline bool canSupplyVariantContext(ID pattern) const {
            for (;;) {
                const auto& type = result.table[pattern];
                if (type.form != TypeForm::Array && type.form != TypeForm::Slice && type.form != TypeForm::Pointer
                    && type.form != TypeForm::Nullable && type.form != TypeForm::Mutable)
                    return type.form == TypeForm::Nominal || type.form == TypeForm::Closure || type.form == TypeForm::Function
                        || dependentVariantContext(pattern);
                pattern = type.parts.front();
            }
        }

        inline void finishSelectedBranchSource(FileID file, ExprID id, BranchSource declared) {
            const auto site = patternSite(file, id.index);
            const auto chosen = local.expressionPatterns.find(site);
            if (chosen == local.expressionPatterns.end()) return;
            if (!canSupplyVariantContext(chosen->second) && !canSupplyVariantContext(declared.pattern)) {
                chosen->second = declared.partial ? deferred : declared.pattern;
                return;
            }
            // Only the definition check compares all available sources. A
            // discarded arm's declaration can describe an invalid expression.
            if (declared.partial || declared.pattern != chosen->second)
                local.variantOnlyExpressions.insert(site);
        }

        inline Expected ifArmContext(FileID file, const IfExpr& branch, BodySyntax arm, BodySyntax peer, ID pattern, Expected context) {
            if (const auto expr = branchValue(file, branch.label, arm); expr && namedEmptyVariant(file, *expr, pattern)) {
                if (concreteType(pattern)) return fixedType(pattern);
                if (const auto other = branchValue(file, branch.label, peer)) {
                    const auto type = branchBindingType(use(file, ungroup(file, *other)));
                    if (result.table[type].declaration == result.table[pattern].declaration) return {type, pattern};
                }
            }
            return context;
        }

        inline bool unboundBranchName(FileID file, ExprID expr) const {
            expr = ungroup(file, expr);
            const auto* name = std::get_if<NameExpr>(&ast(file).exprs[expr.index].syntax);
            const auto* resolved = name && !name->arguments && !name->compiler ? use(file, expr) : nullptr;
            return resolved && resolved->target.status == NameStatus::None;
        }

        template<typename Check>
        inline void recordDefinitionBranches(Check check) {
            if (!recordingDefinitionBranches || speculative || validatingDefault()) return;
            // The editor needs the expression and binding records of every
            // arm. Their exits and diagnostics belong only to the instance
            // that eventually selects them.
            auto saved = controls;
            const auto firstIssue = result.diagnostics.size();
            const auto firstExit = operandExits.size();
            const auto entry = reachable;
            const auto returns = mayReturn;
            const bool explained = expressionError && *expressionError;
            const bool previous = std::exchange(replayingDefinitionBranches, true);
            check();
            replayingDefinitionBranches = previous;
            controls = std::move(saved);
            result.diagnostics.resize(firstIssue);
            operandExits.resize(firstExit);
            reachable = entry;
            mayReturn = returns;
            if (expressionError) *expressionError = explained;
        }

        inline ID infer(FileID file, ExprID id, Expected targetType, ExpressionUse context) {
            const auto expected = targetType.type;
            const auto& node = ast(file).exprs[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorExpr>(syntax)) return error;
            if (targetType.operandProbe) {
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
                    return LiteralTyper{result.table, result.diagnostics, node.source, record(file, id), expressionError}
                        .quoted(token, kind == TokenKind::Character,
                            kind == TokenKind::String && expected == deferred ? targetType.stringLiteral : expected);
                if (token == "void") {
                    if (result.table[expected].name == "void") {
                        setConstant(file, id, result.table.intern({TypeForm::ValueArgument, {}, {expected}}));
                        return expected;
                    }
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
                if (possibleFieldPack(base) && !base->expansion && path->segment.name && interner.text(path->segment.name->symbol) == "len") {
                    if (const auto* expr = std::get_if<ExprID>(&path->base)) {
                        const auto pack = memberPack(file, ungroup(file, *expr));
                        if (pack == error) return error;
                        if (result.table[pack].form == TypeForm::Pack) {
                            record(file, id).builtin = "pack-length";
                            record(file, id).constantBits = result.table[pack].parts.size();
                            return result.table.primitive("usize");
                        }
                    }
                }
                if (base && base->target.kind == "pack" && !base->expansion) return packLength(file, path->base, path->segment, &record(file, id));
            }
            if (std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<PathExpr>(syntax))
                return inferName(file, id, targetType, context);
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) {
                if (selectedVariantSyntax(file, id)) if (const auto selected = variant(file, id, targetType)) return *selected;
                const auto value = expression(file, group->expression, targetType, false, context);
                const auto& inner = record(file, group->expression);
                auto& outer = record(file, id);
                if (context == ExpressionUse::Callee) outer = inner;
                else {
                    outer.constantBits = inner.constantBits;
                    outer.constantValue = inner.constantValue;
                    outer.unevaluatedConstant = inner.unevaluatedConstant;
                }
                return value;
            }
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto actual = checker().callType(file, id, *call, targetType);
                if (actual.index > inferred.index && !targetType.operandProbe && !targetType.allowUntyped) {
                    const auto& selected = record(file, id);
                    const auto callee = ungroup(file, call->callee);
                    if (selected.builtin.empty() && !selected.dispatchSlot)
                        requireExpression(file, callee, record(file, callee).type, RequiredOperation::CallTarget);
                    if (selected.target && !selected.instance && !selected.dispatchSlot) {
                        const Site site{selected.target->file, selected.target->declaration.index};
                        const auto enclosing = owners.find(site);
                        if (generics.contains(site) || (enclosing != owners.end() && typeParameters.contains(enclosing->second)
                            && std::holds_alternative<FunctionDecl>(syntaxOf(*selected.target))))
                            requireExpression(file, id, deferred, RequiredOperation::CallTarget);
                    }
                }
                return actual;
            }
            if (const auto* lambda = std::get_if<LambdaExpr>(&syntax))
                return inferLambda(file, id, *lambda);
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
                const auto form = result.table[type].form;
                if (range->first && range->last && (form == TypeForm::Range || form == TypeForm::InclusiveRange)) {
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
                if (const auto handle = reflectionHandle(file, id))
                    return handle->owner.index <= inferred.index ? handle->owner : reflectionValueError(node.source);
                return inferIndex(file, id, *subscript, targetType, context);
            }
            if (const auto* member = std::get_if<MemberExpr>(&syntax))
                return inferMember(file, id, *member, context);
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax))
                return inferPostfix(file, id, *postfix);
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax))
                return inferPrefix(file, id, *prefix, targetType, context, constants);
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return conversion(file, id, *cast, targetType);
            if (const auto* construct = std::get_if<ConstructionExpr>(&syntax)) {
                const auto firstDiagnostic = result.diagnostics.size();
                auto target = typeArgument(file, construct->constructor);
                if (target == error && result.diagnostics.size() == firstDiagnostic + 1
                    && result.diagnostics.back().code == "type.name-category") {
                    const auto base = operandRange(file, construct->constructor);
                    const auto list = ast(file).exprs[construct->initializer.index].source;
                    const auto source = index.files.at(file)->sourceBytes;
                    const auto* name = operandName(file, construct->constructor);
                    if ((!name || name->target.kind != "module") && base.end < list.begin && list.begin < source.size()
                        && source[list.begin] == '[' && source.substr(base.end, list.begin - base.end).find_first_of("\r\n") == source.npos) {
                        const SourceRange gap{file, base.end, list.begin};
                        result.diagnostics.pop_back();
                        if (std::ranges::none_of(result.diagnostics, [&](const Diagnostic& diagnostic) {
                            return diagnostic.code == "parse.postfix-adjacency" && diagnostic.range == gap;
                        })) result.diagnostics.push_back(postfixAdjacency(source, gap, "["));
                        const auto* operand = std::get_if<ExprID>(&construct->constructor);
                        const auto* init = std::get_if<InitializerExpr>(&ast(file).exprs[construct->initializer.index].syntax);
                        if (!operand || !init || init->items.size() != 1) return error;
                        const auto& item = init->items.front();
                        if (!item.value || item.repeat || item.useDefault || item.spread || item.expansion || !item.errors.empty())
                            return error;
                        record(file, id).recoveredIndex = IndexExpr{*operand, *item.value, false};
                        return inferIndex(file, id, *record(file, id).recoveredIndex, targetType, context);
                    }
                }
                const auto value = expression(file, construct->initializer, {target, writtenPattern(file, construct->constructor, target)});
                record(file, id).constantValue = record(file, construct->initializer).constantValue;
                return value;
            }
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) return initializer(file, id, *init, targetType);
            if (const auto* assign = std::get_if<AssignmentExpr>(&syntax)) {
                const auto op = interner.text(assign->operation);
                const auto left = expression(file, assign->left, fixedType(deferred), false, ExpressionUse::MutablePlace);
                if (left == error || result.table[left].name == "^") return left;
                if (left != deferred && category(file, assign->left) != ValueCategory::Place)
                    return fail(node.source, "type.assignment-place", "The left operand of an assignment must be a place.");
                if (left == deferred) return deferred;
                if (op == "=" || op == ":=") {
                    if (finalExpression(file, assign->right, {left, expressionPattern(file, assign->left)}) == error) return error;
                }
                else {
                    const auto value = binaryType(file, id, assign->left, assign->right, op.substr(0, op.size() - 1), left);
                    record(file, id).constantBits.reset();
                    if (value == error || value == deferred || result.table[value].name == "^") return value;
                    if (!result.table.accepts(left, value, false))
                        return fail(node.source, "type.mismatch", "The operator result cannot be assigned back to this place.");
                }
                return result.table.primitive("void");
            }
            if (const auto* test = std::get_if<ComparisonExpr>(&syntax)) return comparison(file, id, *test);
            if (const auto* match = std::get_if<MatchExpr>(&syntax)) {
                if (current && !local.variantOnlyExpressions.empty()) local.variantOnlyExpressions.erase(patternSite(file, id.index));
                const auto source = expression(file, match->scrutinee, fixedType(deferred), false, ExpressionUse::Consuming);
                evaluatesConsumingMatch |= matchSubject(file, match->scrutinee) != match->scrutinee;
                return matchType(file, id, match->body, {source, expressionPattern(file, match->scrutinee)}, targetType,
                    context == ExpressionUse::Discarded, match->label, match->scrutinee, nullptr, false, context);
            }
            if (const auto* unwrap = std::get_if<UnwrapExpr>(&syntax)) return unwrapType(file, id, *unwrap);
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                if (current && !local.variantOnlyExpressions.empty()) local.variantOnlyExpressions.erase(patternSite(file, id.index));
                // At a generic declaration the condition has no concrete arguments yet.
                // Checking either arm here could diagnose code that all instances discard.
                if (evaluatingDefault && !current && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source)) {
                    evaluatingDefault->pendingCondition = true;
                    return deferred;
                }
                const auto choice = checker().chooseBranch(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                const auto known = choice.known;
                const auto pending = choice.pending;
                if (pending) return deferred;
                const bool parameterCondition = current && expected.index <= inferred.index
                    && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source);
                const bool definitionChoice = checkingDefinitions && !known && parameterCondition && !runtimeInput(file, branch->head.condition);
                if (definitionChoice)
                    record(file, id).instanceSelectedBranch = true;
                const bool collectSource = !branch->head.type && (definitionChoice || (known && parameterCondition));
                const auto declared = collectSource ? branchExpressionSource(file, id) : BranchSource{};
                const auto source = declared.partial ? declared.dependency : declared.pattern;
                const auto checkArm = [&](BodySyntax arm, BodySyntax peer) {
                    auto target = collectSource ? ifArmContext(file, *branch, arm, peer, source, targetType) : targetType;
                    if (known && collectSource && target.type.index <= inferred.index) {
                        if (const auto expr = branchValue(file, branch->label, arm); expr && unboundBranchName(file, *expr)) {
                            const auto candidate = checkedArmSource(file, id, peer, branch->label).pattern;
                            if (concreteType(candidate) && namedEmptyVariant(file, *expr, candidate)) target = fixedType(candidate);
                        }
                    }
                    const auto previous = std::exchange(controls.back().expected, target);
                    const auto value = branchType(file, arm, target, false, context);
                    controls.back().expected = previous;
                    return value;
                };
                if (definitionChoice && !branch->head.type && source != deferred) {
                    recordDefinitionBranches([&] {
                        controls.push_back({ControlKind::Value, branch->label, {id}, targetType});
                        checkArm(branch->thenBranch, branch->otherwise);
                        checkArm(branch->otherwise, branch->thenBranch);
                    });
                    local.expressionPatterns[patternSite(file, id.index)] = source;
                    return result.table[branchSourceBase(source)].form == TypeForm::Nominal ? source : deferred;
                }
                controls.push_back({ControlKind::Value, branch->label, {id}, targetType});
                if (known) {
                    const auto chosen = *known ? branch->thenBranch : branch->otherwise;
                    const auto arm = checkArm(chosen, *known ? branch->otherwise : branch->thenBranch);
                    const auto actual = arm.reachesEnd ? arm.type : result.table.primitive("^");
                    if (const auto* expr = std::get_if<ExprID>(&chosen)) {
                        setConstant(file, id, knownValue(file, *expr, actual));
                        record(file, id).unevaluatedConstant = record(file, *expr).unevaluatedConstant;
                        record(file, id).selectedBranch = *expr;
                    }
                    finishBranches(file, actual);
                    if (collectSource) finishSelectedBranchSource(file, id, declared);
                    return actual;
                }
                const auto dependentDup = checkingDefinitions && evaluatingDupCondition
                    && !concreteType(evaluatingDupCondition->owner)
                    && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source);
                const auto checkBranch = [&](BodySyntax arm, BodySyntax peer) {
                    const auto previous = std::exchange(deferDependentDupQuery, deferDependentDupQuery || dependentDup);
                    const auto value = checkArm(arm, peer);
                    deferDependentDupQuery = previous;
                    return value;
                };
                const auto [a, thenReachesEnd] = checkBranch(branch->thenBranch, branch->otherwise);
                const auto saved = std::exchange(runtimeElseIf, Site{file, bodyRange(file, branch->otherwise).begin});
                const auto [b, elseReachesEnd] = checkBranch(branch->otherwise, branch->thenBranch);
                runtimeElseIf = saved;
                const auto reachesEnd = thenReachesEnd || elseReachesEnd;
                const auto never = result.table.primitive("^");
                if (collectSource && source != deferred && a != error && b != error) {
                    // The arms do not need a common concrete type at the
                    // definition. Carry their shared shape to enclosing uses.
                    const auto common = a == b || result.table[b].name == "^" ? a : result.table[a].name == "^" ? b : deferred;
                    finishBranches(file, reachesEnd ? common : never);
                    local.expressionPatterns[patternSite(file, id.index)] = source;
                    if (!reachesEnd) return never;
                    return common == deferred && result.table[branchSourceBase(source)].form == TypeForm::Nominal ? source : common;
                }
                const auto common = commonResult(node.source, a, b, expected);
                const auto actual = reachesEnd ? common : never;
                finishBranches(file, actual);
                return actual;
            }
            return deferred;
        }

        inline void finishBranches(FileID file, ID common) {
            const auto& frame = controls.back();
            if (common != deferred && common != inferred && common != error && result.table[common].name != "^") {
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

        struct BranchResult {
            ID type;
            bool reachesEnd;
        };

        inline BranchResult branchType(FileID file, BodySyntax body, Expected expected, bool discarded, ExpressionUse context = ExpressionUse::Value) {
            const auto previousExits = std::exchange(controls.back().exits, false);
            const auto previousValue = std::exchange(controls.back().value, deferred);
            auto value = result.table.primitive("^");
            bool normal;
            if (const auto* expr = std::get_if<ExprID>(&body)) {
                const auto use = discarded ? ExpressionUse::Discarded : ExpressionUse::Value;
                const auto actual = expression(file, *expr, discarded || expected.type == inferred ? fixedType(deferred) : expected, false, context == ExpressionUse::Index ? context : use);
                value = convertedType(file, *expr, actual);
                normal = result.table[value].name != "^";
                if (!discarded && normal) controls.back().values.push_back(*expr);
            } else {
                normal = checker().statement(file, std::get<StmtID>(body), returnType);
            }
            const auto exits = controls.back().exits;
            const auto exitValue = std::exchange(controls.back().value, previousValue);
            controls.back().exits |= previousExits;
            if (discarded) return {result.table.primitive(normal || exits ? "void" : "^"), normal || exits};
            if (normal && std::holds_alternative<StmtID>(body))
                return {fail(closing(bodyRange(file, body)), "type.branch-value", "A path through this block ends without a value."), true};
            // An unreachable exit can contribute a value without completing the branch.
            if (exits || exitValue != deferred) value = commonResult(bodyRange(file, body), value, exitValue, expected.type);
            return {value, normal || exits};
        }

        std::map<FileID, std::map<std::size_t, SourceRange>> patternInitializers;

        inline bool dependentPattern(SourceRange pattern) {
            if (dependsOnParameter(pattern)) return true;
            auto [entry, fresh] = patternInitializers.try_emplace(pattern.file);
            const auto& tree = ast(pattern.file);
            if (fresh) for (const auto& node : tree.decls) {
                if (const auto* vars = std::get_if<VariableDecl>(&node.syntax))
                    for (const auto& variable : vars->declarators) if (variable.name)
                        entry->second.emplace(variable.name->at.source.begin, tree.exprs[variable.initializer.index].source);
            }
            const auto& bindings = entry->second;
            const auto& uses = typedUses.at(pattern.file);
            std::set<std::size_t> visited;
            const auto depends = [&](this const auto& inspect, SourceRange expr) -> bool {
                if (dependsOnParameter(expr)) return true;
                auto it = std::ranges::lower_bound(uses, expr.begin, {}, [](const NameUse* use) { return use->range.begin; });
                for (; it != uses.end() && (*it)->range.begin < expr.end; ++it) {
                    const auto& target = (*it)->target;
                    if (target.status != NameStatus::Local || target.binding->file != expr.file) continue;
                    const auto binding = target.binding->begin;
                    if (const auto initializer = bindings.find(binding); initializer != bindings.end()
                        && visited.insert(binding).second && inspect(initializer->second)) return true;
                }
                return false;
            };
            return depends(pattern);
        }

        inline ExprID matchSubject(FileID file, ExprID id) const {
            const auto* prefix = std::get_if<PrefixExpr>(&ast(file).exprs[ungroup(file, id).index].syntax);
            return prefix && interner.text(prefix->operation) == "~" ? prefix->operand : id;
        }

        inline ID matchType(
            FileID file,
            ExprID id,
            const MatchBody& body,
            Expected scrutinee,
            Expected expected,
            bool discarded,
            std::optional<SpelledName> label,
            std::optional<ExprID> subject = {},
            const std::vector<DeclarationRef>* failures = nullptr,
            bool patternsOnly = false,
            ExpressionUse context = ExpressionUse::Value
        ) {
            const auto source = scrutinee.type;
            if (source == error || source == deferred || result.table[source].name == "^") return source;
            const auto* members = membersOf(source);
            if (members && !concreteType(source) && !(checkingDefinitions && members->enumeration)) return deferred;
            const bool enumeration = members && members->enumeration;
            if ((!integerType(source) && !enumeration) || (enumeration && enumTag(*members) == result.table.primitive("void")))
                return fail(body.at.source, "type.match-source", "Match an integer or a tagged enum.");
            const bool unknownVariants = enumeration && !members->completeBody;
            std::set<std::size_t> remaining;
            if (enumeration) for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                if (!failures || std::ranges::any_of(*failures, [&](auto ref) { return ref == *identityOf(target); })) remaining.insert(name.index);
            }
            const auto variantCount = remaining.size();
            std::set<std::size_t> fixedVariants;
            const auto& name = result.table[source].name;
            const IntegerValue integer{enumeration ? 64 : TypeTable::width(name), !enumeration && name.starts_with('i')};
            if (subject) subject = matchSubject(file, *subject);
            auto known = subject ? knownValue(file, *subject, source) : deferred;
            if (hasAddressConstant(known) || hasStoredResource(known)) known = deferred;
            const auto& constant = result.table[known];
            auto bits = constant.bits;
            if (bits && integer.signedType) *bits ^= integer.sign();
            bool pending = subject && known == deferred &&
                ((checkingDefinitions && (definitionPendingMatches.contains({file, id.index})
                    || (dependentPattern(ast(file).exprs[subject->index].source) && !runtimeInput(file, *subject))))
                    || (validatingDefault() && pendingConstant(file, *subject)));
            std::optional<SelectedMatch> selected;
            bool dependentSelection = subject && dependentPattern(ast(file).exprs[subject->index].source);
            const auto select = [&](std::size_t index, std::optional<PatternID> pattern = {}) {
                if (!selected && !pending) selected = SelectedMatch{index, pattern};
            };
            IntegerCoverage coverage, fixedCoverage;
            bool exhaustive = unknownVariants, fixedExhaustive = false, valid = true, normal = false;
            struct Payload { SpelledName name; Expected type; PatternID pattern; };
            std::vector<std::vector<Payload>> payloads(body.arms.size());
            auto& patterns = record(file, id).patterns;
            patterns.clear();
            for (std::size_t i = 0; i < body.arms.size(); ++i) {
                const auto& arm = body.arms[i];
                if (arm.otherwise) {
                    if (known != deferred) select(i);
                    if (fixedExhaustive || (!unknownVariants && enumeration && fixedVariants.size() == variantCount)) {
                        const auto count = result.diagnostics.size();
                        const auto start = arm.at.source.begin;
                        const SourceRange keyword{file, start, start + 4};
                        fail(keyword, "type.unreachable-pattern", "Earlier patterns already cover every value.");
                        markDefinitionOperation(count, keyword);
                    }
                    fixedExhaustive = exhaustive = true;
                }
                ID bound = deferred;
                if (!unknownVariants) for (auto pattern : arm.patterns) {
                    const auto& p = ast(file).patterns[pattern.index];
                    const bool dependent = dependentPattern(p.source);
                    dependentSelection |= dependent;
                    const auto patternError = [&](const char* code, const char* reason) {
                        const auto count = result.diagnostics.size();
                        fail(p.source, code, reason);
                        markDefinitionOperation(count, p.source);
                    };
                    const auto* item = std::get_if<OperandPattern>(&p.syntax);
                    if (!item) { valid = false; continue; }
                    auto expr = item->expression;
                    TypedPattern info{pattern, i};
                    if (enumeration) {
                        expr = ungroup(file, expr);
                        const auto* call = std::get_if<CallExpr>(&ast(file).exprs[expr.index].syntax);
                        const auto callee = call ? call->callee : item->expression;
                        const auto operand = ungroup(file, callee);
                        const auto* entry = use(file, operand);
                        std::optional<DeclarationRef> selection;
                        bool reflected = false, dependentVariant = dependent;
                        const auto direct = [&](Symbol name) -> std::optional<DeclarationRef> {
                            const auto found = members->names.find(name);
                            if (found == members->names.end() || found->second.kind != "variant") return {};
                            return *identityOf(found->second);
                        };
                        const auto* path = std::get_if<PathExpr>(&ast(file).exprs[operand.index].syntax);
                        if (path && entry && entry->name && (entry->target.kind == "variant" || entry->target.kind == "type-dependent")) {
                            const auto named = result.table.valueType(pathOwner(file, operand, *path));
                            if (named == error) { valid = false; continue; }
                            if (matchesPathOwner(file, *path, named, source, p.source))
                                selection = direct(*entry->name);
                        } else if (callee != operand) {
                            if (const auto handle = reflectionHandle(file, operand)) {
                                if (handle->owner == error) { valid = false; continue; }
                                if (handle->kind == HandleKind::Variant && handle->owner == source) {
                                    selection = handleMember(*handle);
                                    reflected = true;
                                    dependentVariant |= handle->binding.has_value() || (entry && entry->expansion);
                                }
                            }
                        } else if (entry && entry->name && std::holds_alternative<NameExpr>(ast(file).exprs[operand.index].syntax)) {
                            selection = direct(*entry->name);
                        }
                        if (!selection) {
                            if (known != deferred && !selected && dependent && (checkingDefinitions || patternsOnly)) pending = true;
                            patternError("type.variant-pattern", "Use a variant of the matched enum.");
                            valid = false;
                            continue;
                        }
                        const auto ref = *selection;
                        info.variant = ref;
                        if (constant.variant == std::optional{std::tuple{ref.file, ref.declaration.index, ref.declarator}})
                            select(i, pattern);
                        if (failures && std::ranges::none_of(*failures, [&](auto item) { return item == ref; })) {
                            patternError("type.failure-pattern", "Only failure variants can be matched here.");
                            valid = false; continue;
                        }
                        const auto& v = variantItem(ref);
                        const auto symbol = v.name->symbol.index;
                        remaining.erase(symbol);
                        if (!dependentVariant && !fixedVariants.insert(symbol).second)
                            patternError("type.unreachable-pattern", "An earlier pattern already handles this variant.");
                        if (call) {
                            const auto payload = v.payload ? memberTypes(scrutinee, type(ref.file, *v.payload)) : fixedType(result.table.primitive("void"));
                            const auto* arg = call->arguments.items.size() == 1 ? &call->arguments.items.front() : nullptr;
                            const auto* binding = arg && arg->value && !arg->name && !arg->expansion
                                ? std::get_if<NameExpr>(&ast(file).exprs[arg->value->index].syntax) : nullptr;
                            if (!v.payload) {
                                patternError("type.pattern-payload", "This variant has no payload to bind.");
                            } else if (binding && binding->name && !binding->arguments) {
                                info.binding = binding->name->at.source;
                                info.payload = payload.type;
                                if (bound != deferred && bound != info.payload)
                                    patternError("type.pattern-binding", "The alternatives bind different payload types.");
                                bound = info.payload;
                                payloads[i].push_back({*binding->name, payload, pattern});
                            } else if (reflected) patternError("type.pattern-payload", "Write one payload binding name in parentheses.");
                        }
                        exhaustive |= remaining.empty();
                    }
                    else {
                        const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[expr.index].syntax);
                        const auto number = [&](ExprID value) -> std::optional<std::uint64_t> {
                            auto actual = expression(file, value, fixedType(source));
                            if (actual == error) return {};
                            auto bits = record(file, value).constantBits;
                            if (!bits && actual != deferred && !(checkingDefinitions && dependent)) {
                                const auto before = result.diagnostics.size();
                                failConstant(file, value, {"type.constant-pattern", "An integer pattern must be compile-time known.", p.source});
                                markDefinitionOperation(before, p.source);
                            }
                            if (bits && integer.signedType) *bits ^= integer.sign();
                            return bits;
                        };
                        auto low = range ? (range->first ? number(*range->first) : std::optional<std::uint64_t>{0}) : number(expr);
                        auto high = range ? (range->last ? number(*range->last) : std::optional{integer.mask()}) : low;
                        if (!low || !high) {
                            if (known != deferred && !selected && dependent) pending = true;
                            valid = false;
                            continue;
                        }
                        const bool exclusive = range && range->last && !range->inclusive;
                        const bool canMatch = !exclusive || *high != 0;
                        if (canMatch && bits && *low <= *bits && *bits <= *high - exclusive) select(i, pattern);
                        if (canMatch) coverage.insert(*low, *high - exclusive);
                        if (!dependent) {
                            if (!canMatch || !fixedCoverage.insert(*low, *high - exclusive))
                                patternError("type.unreachable-pattern", "This pattern matches no remaining values.");
                            fixedExhaustive |= fixedCoverage.covers(0, integer.mask());
                        }
                        exhaustive |= coverage.covers(0, integer.mask());
                    }
                    patterns.push_back(info);
                }
            }
            record(file, id).selectedMatch = selected;
            if (patternsOnly) return source;
            const auto exhaustiveError = !exhaustive && valid;
            if (exhaustiveError) {
                const auto at = closing(body.at.source);
                const auto before = result.diagnostics.size();
                Diagnostic diagnostic{"type.match-exhaustive", "The match must cover every possible value.", at};
                if (recordEditorActions && !speculative && !checkingDefinitions && enumeration && !remaining.empty()
                    && (!current || (!dependentSelection && scrutinee.pattern == source))) {
                    std::vector<std::string> arms;
                    for (auto ref : members->variants) {
                        const auto& variant = variantItem(ref);
                        if (variant.name && remaining.contains(variant.name->symbol.index))
                            arms.push_back(std::string(interner.text(variant.name->symbol)) + " {...}");
                    }
                    const auto source = index.files.at(file)->sourceBytes;
                    if (!arms.empty() && at.begin < source.size() && source[at.begin] == '}') {
                        const auto example = body.arms.empty() ? std::nullopt : std::optional{body.arms.front().at.source.begin};
                        diagnostic.fixes.push_back({"Add missing match branches", {appendBodyItems(source, body.at.source, example, arms)}, true});
                    }
                }
                fail(std::move(diagnostic));
                markDefinitionOperation(before, at);
            }
            for (std::size_t i = 0; i < body.arms.size(); ++i)
                if (!pending) markBranch(bodyRange(file, body.arms[i].body), !selected || selected->arm == i);
            const bool inferSource = current && !discarded && expected.type.index <= inferred.index && (pending || (selected && dependentSelection));
            if (pending && inferSource && checkingDefinitions)
                for (const auto& arm : payloads) for (const auto& payload : arm) bind(payload.name, payload.type);
            const auto armSources = [&] {
                std::vector<std::pair<std::optional<ExprID>, BranchSource>> sources;
                for (const auto& arm : body.arms) {
                    const auto expr = branchValue(file, label, arm.body);
                    const auto evidence = pending && checkingDefinitions ? checkedArmSource(file, id, arm.body, label)
                        : expr ? branchExpressionSource(file, *expr) : BranchSource{};
                    sources.emplace_back(expr, evidence);
                }
                return branchSource(file, id, sources);
            };
            const auto declared = !inferSource ? BranchSource{} : pending && checkingDefinitions
                ? editorBranchSource(file, id, armSources) : armSources();
            const auto pattern = declared.partial ? declared.dependency : declared.pattern;
            if (pending) {
                record(file, id).instanceSelectedBranch = true;
                recordDefinitionBranches([&] {
                    controls.push_back({discarded ? ControlKind::Statement : ControlKind::Value, label, {id}, expected});
                    for (std::size_t i = 0; i < body.arms.size(); ++i) {
                        for (const auto& payload : payloads[i]) bind(payload.name, payload.type);
                        const auto& arm = body.arms[i];
                        auto target = expected;
                        if (const auto expr = branchValue(file, label, arm.body); expr && concreteType(pattern)
                            && namedEmptyVariant(file, *expr, pattern)) target = fixedType(pattern);
                        controls.back().expected = target;
                        branchType(file, arm.body, target, discarded, context);
                    }
                });
                if (pattern != deferred) local.expressionPatterns[patternSite(file, id.index)] = pattern;
                if (expected.type.index > inferred.index) return expected.type;
                return result.table[branchSourceBase(pattern)].form == TypeForm::Nominal ? pattern : deferred;
            }
            ID answer = result.table.primitive("^");
            controls.push_back({discarded ? ControlKind::Statement : ControlKind::Value, label, {id}, expected});
            for (std::size_t i = 0; i < body.arms.size(); ++i) {
                if (selected && selected->arm != i) continue;
                const auto& arm = body.arms[i];
                const bool hasPayload = selected && selected->pattern && !constant.elements.runs.empty()
                    && std::ranges::any_of(payloads[i], [&](const Payload& payload) { return payload.pattern == *selected->pattern; });
                for (const auto& payload : payloads[i]) {
                    bind(payload.name, payload.type);
                    if (hasPayload) rememberBindingConstant(payload.name.at.source, constant.elements.at(0));
                }
                auto armExpected = expected;
                if (const auto expr = branchValue(file, label, arm.body); inferSource && expr && unboundBranchName(file, *expr)) {
                    auto candidate = pattern;
                    if (!concreteType(candidate)) {
                        candidate = deferred;
                        for (std::size_t peer = 0; peer < body.arms.size(); ++peer) if (peer != i) {
                            for (const auto& payload : payloads[peer]) bind(payload.name, payload.type);
                            const auto evidence = checkedArmSource(file, id, body.arms[peer].body, label).pattern;
                            if (evidence.index <= inferred.index) continue;
                            candidate = candidate == deferred ? evidence : mergeBranchSources(file, id, candidate, evidence);
                        }
                    }
                    if (concreteType(candidate) && namedEmptyVariant(file, *expr, candidate))
                        armExpected = controls.back().expected = fixedType(candidate);
                }
                const auto [value, reachesEnd] = branchType(file, arm.body, armExpected, discarded, selected ? context : ExpressionUse::Value);
                if (selected) {
                    if (const auto* expr = std::get_if<ExprID>(&arm.body)) {
                        setConstant(file, id, knownValue(file, *expr, value));
                        record(file, id).unevaluatedConstant = record(file, *expr).unevaluatedConstant;
                        record(file, id).selectedBranch = *expr;
                    }
                    answer = value;
                } else if (!discarded) answer = commonResult(arm.at.source, answer, value, expected.type);
                normal |= reachesEnd;
            }
            if (!normal) answer = result.table.primitive("^");
            finishBranches(file, discarded ? deferred : answer);
            if (selected && inferSource) finishSelectedBranchSource(file, id, declared);
            if (exhaustiveError) return error;
            return discarded ? result.table.primitive(normal || !exhaustive ? "void" : "^") : answer;
        }

        inline ID forwardFailures(FileID file, ExprID id, ID source, SourceRange at) {
            const auto& from = result.table[source];
            const auto& to = result.table[returnType];
            const auto unit = result.table.primitive("void");
            if (returnType == error) return error;
            if (from.form == TypeForm::Nullable) {
                if (returnType == deferred || to.form == TypeForm::Parameter || to.form == TypeForm::Nullable) return unit;
                return fail(at, "type.unwrap-return", "The return type must be nullable to forward `null`.");
            }
            if (!concreteType(returnType) || !concreteType(source)) return unit;
            if (from.declaration != to.declaration)
                return fail(at, "type.unwrap-return", "Forward a failure to a type of the same enum declaration.");

            std::vector<DeclarationRef> targets;
            if (checker().successType(at, {returnType, returnPattern}, targets).type == error) return error;
            auto& checked = record(file, id);
            for (auto failure : checked.failures) {
                if (std::ranges::find(targets, failure) == targets.end())
                    return fail(at, "type.unwrap-return", "The return type does not contain this failure variant.");
                const auto payload = variantItem(failure).payload;
                const auto written = payload ? type(failure.file, *payload) : unit;
                const auto provided = specializeType(source, written);
                const auto expected = specializeType(returnType, written);
                if (!result.table.accepts(expected, provided, false))
                    return fail(at, "type.unwrap-return", "The failure payload cannot convert to the return variant's payload type.");
                checked.forwardedFailures.push_back({failure, provided, implicitConversions(provided, expected)});
            }
            return unit;
        }

        inline ID unwrapType(FileID file, ExprID id, const UnwrapExpr& unwrap) {
            const auto at = ast(file).exprs[id.index].source;
            const auto source = expression(file, unwrap.operand);
            if (result.table[source].name == "^") return source;
            auto& failures = record(file, id).failures;
            failures.clear();
            record(file, id).forwardedFailures.clear();
            const Expected input{source, expressionPattern(file, unwrap.operand)};
            const auto success = checker().successType(at, input, failures);
            const auto payload = success.type;
            if (payload == error || payload == deferred) return payload;
            if (current) local.expressionPatterns[patternSite(file, id.index)] = success.pattern;
            const auto& handler = unwrap.handler;
            if (handler.match) {
                if (result.table[source].form == TypeForm::Nullable)
                    return fail(handler.match->arms.empty() ? handler.at.source : handler.match->arms.front().at.source, "type.unwrap-match", "A nullable value has no failure variants to match.", "Write a block handler after `else`.");
                if (matchType(file, id, *handler.match, input, success, result.table[payload].name == "void", {}, {}, &failures) == error) return error;
            }
            else if (handler.block) {
                const bool hasPayload = result.table[payload].name != "void";
                controls.push_back({hasPayload ? ControlKind::Value : ControlKind::PayloadlessHandler, {}, {id}, success});
                const bool fallsThrough = checker().statement(file, *handler.block, returnType);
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
                    const auto type = result.table[returnType].name == "^"
                        ? expression(file, *handler.value) : finalExpression(file, *handler.value, {returnType, returnPattern});
                    if (result.table[returnType].name == "^" && result.table[type].name != "^")
                        return fail(handler.at.source, "type.noreturn", "A function returning `^` cannot return.");
                    if (type == error) return error;
                    if (reachable && result.table[type].name != "^") mayReturn = true;
                }
                else if (op == "return") {
                    if (handler.forwardFailure) {
                        if (forwardFailures(file, id, source, handler.at.source) == error) return error;
                    } else if (result.table[returnType].name == "^") {
                        return fail(handler.at.source, "type.noreturn", "A function returning `^` cannot return.");
                    } else if (concreteType(returnType) && result.table[returnType].name != "void") {
                        return fail(handler.at.source, "type.return-value",
                            "A return value of type " + diagnosticCode(result.table.spelling(returnType)) + " is required.");
                    }
                }
                else if (op == "break" || op == "continue") record(file, id).exit = checker().checkExit(file, handler.at.source, handler.label, handler.value, op == "continue");
            }
            else if (handler.value && expression(file, *handler.value, success) == error) return error;
            return payload;
        }
    };
} // namespace AOO::Frontend