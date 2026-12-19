#pragma once

#include "ArgumentDistribution.hpp"
#include "DeclarationChecker.hpp"
#include "IntegerCoverage.hpp"
#include "TargetLayouts.hpp"

namespace AOO::Frontend {
    struct TypeChecker : DeclarationChecker<TypeChecker> {
        friend struct DeclarationChecker<TypeChecker>;

        inline TypeChecker(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner, std::size_t depth) :
            DeclarationChecker(index, names, interner, depth)
        {}

        inline ProgramTypes check(GenericDefinitions* definitions = nullptr) try {
            recordingAliasApplications = definitions != nullptr;
            auto displayNames = std::make_shared<ConstantDisplayNames>();
            for (const auto& [site, members] : index.members) {
                auto& compound = displayNames->compounds.emplace(site, ConstantDisplayNames::Compound{members.positional, {}}).first->second;
                for (auto field : members.fields) {
                    const auto* declaration = std::get_if<FieldDecl>(&syntaxOf(field));
                    const auto name = declaration ? declaration->fields[field.declarator].name : std::nullopt;
                    compound.fields.emplace_back(name ? interner.text(name->symbol) : std::string_view{});
                }
                if (members.enumeration) for (const auto& [symbol, target] : members.names) {
                    const auto* ref = identityOf(target);
                    if (ref && target.kind == "variant") displayNames->variants.emplace(Key{ref->file, ref->declaration.index, ref->declarator}, interner.text(symbol));
                }
            }
            result.table.constantNames = std::move(displayNames);
            for (const auto& [file, input] : index.files) {
                result.files[file].expressions.resize(input->ast.exprs.size());
                literalSubtrees[file].resize(input->ast.exprs.size());
                auto& uses = parameterUses[file];
                auto& aliases = aliasUses[file];
                for (const auto& name : names.at(file).uses) {
                    if ((name.target.kind == "comptime-parameter" || name.target.kind == "pack") && name.target.binding) uses.push_back(&name);
                    if (const auto* ref = identity(&name)) {
                        const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
                        if (alias && !alias->trait) aliases.push_back(name.range.begin);
                    }
                }
                std::ranges::sort(aliases);
                std::ranges::sort(uses, {}, [](const NameUse* name) { return name->range.begin; });
                for (const auto& node : input->ast.stmts) {
                    if (const auto* branch = std::get_if<IfStmt>(&node.syntax))
                        indexGuard(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                }
                for (const auto& node : input->ast.exprs) {
                    if (const auto* branch = std::get_if<IfExpr>(&node.syntax))
                        indexGuard(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                    const auto* prefix = std::get_if<PrefixExpr>(&node.syntax);
                    if (!prefix) continue;
                    const auto op = interner.text(prefix->operation);
                    if (op != "&" && op != "~") continue;
                    const auto* root = placeBinding(file, prefix->operand);
                    if (root && root->target.binding) {
                        const auto at = *root->target.binding;
                        exposures[{at.file, at.begin}].push_back(node.source);
                    }
                }
                std::ranges::sort(
                    guards[file],
                    [](const Guard& a, const Guard& b) {
                        return a.arm.begin < b.arm.begin || (a.arm.begin == b.arm.begin && a.arm.end > b.arm.end);
                    }
                );
                for (std::size_t d = 0; d < input->ast.decls.size(); ++d) {
                    const auto* vars = std::get_if<VariableDecl>(&input->ast.decls[d].syntax);
                    if (!vars) continue;
                    for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                        const auto& item = vars->declarators[i];
                        if (item.name && item.comptimeParameters)
                            parametricBindings.emplace(Site{file, item.name->at.source.begin}, DeclarationRef{file, DeclID{d}, i});
                    }
                }
                for (const auto& stmt : input->ast.stmts) {
                    const auto* block = std::get_if<BlockStmt>(&stmt.syntax);
                    if (!block) continue;
                    for (auto child : block->statements) {
                        const auto& item = input->ast.stmts[child.index];
                        const auto* decl = std::get_if<DeclarationStmt>(&item.syntax);
                        if (!decl) continue;
                        const auto* alias = std::get_if<AliasDecl>(&input->ast.decls[decl->declaration.index].syntax);
                        if (alias && alias->trait)
                            localTraits[file].emplace_back(SourceRange{file, item.source.end, stmt.source.end}, DeclarationRef{file, decl->declaration});
                    }
                }
                for (const auto& node : input->ast.types)
                    if (const auto* qual = std::get_if<QualifierType>(&node.syntax); qual && interner.text(qual->qualifier) == "!")
                        warnExplicitMutableVoid(file, qual->type, node.source);
            }
            for (const auto& [owner, members] : index.members) {
                for (const auto& [name, member] : members.names)
                    if (const auto* ref = identityOf(member)) owners.emplace(Site{ref->file, ref->declaration.index}, owner);
                for (auto ref : members.destructors) {
                    owners.emplace(Site{ref.file, ref.declaration.index}, owner);
                    if (ref != members.destructors.front()) fail(ast(ref.file).decls[ref.declaration.index].source, "own.duplicate-destructor", "This type already declares a destructor.");
                }
                for (auto ref : members.duplications)
                    if (ref != members.duplications.front()) fail(ast(ref.file).decls[ref.declaration.index].source, "own.duplicate-dup", "This type already declares a `dup` mode.");
                std::optional<DeclarationRef> condition;
                const auto complement = findOperator(members.operators, "!", 1, 0);
                for (auto ref : members.operators) {
                    owners.emplace(Site{ref.file, ref.declaration.index}, owner);
                    const auto& op = operatorDecl(ref);
                    if (!op.operation.spelling || interner.text(*op.operation.spelling) != "if") continue;
                    const auto at = op.operation.at.source;
                    if (condition) fail(at, "type.condition-duplicate", "The type already declares `op if`.");
                    else condition = ref;
                    if (complement) fail(at, "type.condition-operator", "A type cannot declare both `op if` and `op!`.");
                    if (op.parameters.items.size() != 1 || !op.parameters.items.front().receiver)
                        fail(at, "type.condition-receiver", "`op if` takes exactly one `self` receiver.");
                    if (
                        op.result
                        && std::holds_alternative<BuiltinType>(ast(ref.file).types[op.result->index].syntax)
                        && type(ref.file, *op.result) != result.table.primitive("bool")
                    )
                        fail(at, "type.condition-result", "`op if` must return `bool`.");
                }
            }
            collectTraits();
            for (const auto& [owner, members] : index.members) {
                const auto& node = ast(owner.first).decls[owner.second].syntax;
                const auto* r = std::get_if<TypeDecl>(&node);
                const auto& params = r ? r->parameters : std::get<EnumDecl>(node).parameters;
                if (params) collectParameters(owner, *params, typeParameters);
                if (const auto found = typeParameters.find(owner); found != typeParameters.end()) for (auto block : members.blocks) {
                    const auto& syntax = ast(block.file).decls[block.declaration.index].syntax;
                    const auto* record = std::get_if<TypeDecl>(&syntax);
                    const auto& list = record ? record->parameters : std::get<EnumDecl>(syntax).parameters;
                    if (!list || list->items.size() != found->second.parameters.size()) continue;
                    for (std::size_t i = 0; i < list->items.size(); ++i)
                        if (const auto& name = list->items[i].name) global.bindings.emplace(Site{block.file, name->at.source.begin}, found->second.parameters[i]);
                }
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) collectGeneric(file, id);
            for (const auto& [site, owner] : owners) collectGeneric(site.first, DeclID{site.second});
            for (const auto& [site, members] : index.members)
                for (auto impl : members.implementations) indexImplementation(impl, declarationType({site.first, DeclID{site.second}}));
            for (const auto& module : index.graph.modules)
                for (auto impl : module.implementations) {
                    const auto& decl = std::get<TraitImplementationDecl>(ast(impl.file).decls[impl.declaration.index].syntax);
                    if (decl.target) indexOutOfLineImplementation(impl, *decl.target);
                }
            // The identities of all implementations must be visible before a use
            // in a trait argument, alias or target type can test a constraint.
            collectingImplementations = false;
            concreteTypes.clear();
            for (const auto& [params, args, at, trait] : pendingRequirements)
                if (!requirements(*params, args, at) && trait != deferred) rejectedTypes.insert(trait);
            for (const auto& [owner, at] : pendingTypes)
                if (!permittedType(owner, at)) rejectedTypes.insert(owner);
            pendingRequirements.clear();
            pendingTypes.clear();
            for (auto& [site, generic] : generics) {
                const auto& fn = std::get<FunctionDecl>(ast(site.first).decls[site.second].syntax);
                if (!owners.contains(site)) generic.signature = signature(site.first, fn.result, fn.parameters, TypeForm::Closure);
            }
            for (const auto& [owner, params] : typeParameters) {
                const auto& members = index.members.at(owner);
                for (auto ref : members.duplications) {
                    const auto& d = std::get<DupDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                    if (!d.condition) continue;
                    const auto& tree = ast(ref.file);
                    const auto at = tree.exprs[d.condition->expression.index].source;
                    for (std::size_t i = 0; i < tree.exprs.size(); ++i) {
                        if (tree.exprs[i].source.begin < at.begin || tree.exprs[i].source.end > at.end) continue;
                        const auto q = dupQuery(ref.file, ExprID{i});
                        if (!q) continue;
                        const auto* e = std::get_if<ExprID>(&q->first);
                        const auto* target = e ? identity(use(ref.file, *e)) : nullptr;
                        if (target && target->file == owner.first && target->declaration.index == owner.second && circularDup.emplace(ref.file, i).second)
                            fail(tree.exprs[i].source, "own.dup-cycle", "This condition depends on the `dup` mode it defines.");
                    }
                }
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, false);
            validateDefaults();
            for (const auto& [site, generic] : generics)
                checkGenericSignature(site.first, std::get<FunctionDecl>(ast(site.first).decls[site.second].syntax));
            for (const auto& [site, owner] : owners) {
                if (!typeParameters.contains(owner) || generics.contains(site)) continue;
                if (const auto* method = std::get_if<FunctionDecl>(&ast(site.first).decls[site.second].syntax))
                    checkGenericSignature(site.first, *method);
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, true);
            checkInterfaces();
            std::set<ID> inspected, visiting;
            for (const auto& [owner, members] : index.members) {
                const auto value = declarationType({owner.first, DeclID{owner.second}});
                if (value == deferred || value == error) continue;
                checkLayout(value, inspected, visiting);
            }
            std::size_t checkedInstances = 0;
            const auto checkPendingInstances = [&] {
                do {
                    while (checkedInstances < result.instances.size()) checkInstance(checkedInstances++);
                    completePackedDispatch();
                } while (checkedInstances < result.instances.size());
            };
            checkPendingInstances();
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                if (concreteType(id)) validateImplementations(id);
                duplication(id);
                checkPendingInstances();
                const auto* m = membersOf(id);
                if (!m || result.table[id].parts.empty() || !concreteType(id)) continue;
                for (auto field : m->fields) {
                    if (!fieldBinding(field).initializer) continue;
                    const auto element = result.fieldTypes.find({id, field.file, field.declaration.index, field.declarator});
                    if (element != result.fieldTypes.end()) fieldDefault(field, id, element->second);
                }
                if (!m->destructors.empty()) {
                    const auto ref = m->destructors.front();
                    countInstance(ast(ref.file).decls[ref.declaration.index].source);
                    result.destructorInstances[id] = result.instances.size();
                    FunctionInstance specialized{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, result.table[id].parts, {}, {}};
                    specialized.owner = id;
                    result.instances.push_back(std::move(specialized));
                }
                checkPendingInstances();
            }
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                const auto* m = membersOf(id);

                if (!m || result.table[id].parts.empty() || rejectedTypes.contains(id) || !concreteType(id)) continue;
                checkLayout(id, inspected, visiting);
                if (m->enumeration)
                    for (auto ref : m->blocks) checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
            }
            std::set<Key> checkedGlobals;
            for (const auto& [file, scope] : index.graph.files) for (const auto& [name, binding] : scope.names) {
                const auto* ref = std::get_if<DeclarationRef>(&binding);
                if (!ref || index.cImports.external(*ref)) continue;
                const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
                if (!vars || vars->declarators[ref->declarator].comptimeParameters || !checkedGlobals.emplace(ref->file, ref->declaration.index, ref->declarator).second) continue;
                const auto value = knownValue(ref->file, vars->declarators[ref->declarator].initializer, declarationType(*ref));
                if (value != deferred) result.globalConstants.emplace(Key{ref->file, ref->declaration.index, ref->declarator}, value);
                else {
                    const auto init = vars->declarators[ref->declarator].initializer;
                    const auto at = ast(ref->file).exprs[init.index].source;
                    if (
                        record(ref->file, init).type != error
                        && !pendingConstant(ref->file, init)
                        && !std::ranges::any_of(
                            result.diagnostics,
                            [&](const auto& d) {
                                return d.severity == DiagnosticSeverity::Error && d.range.file == at.file && at.begin <= d.range.begin && d.range.end <= at.end;
                            }
                        )
                    ) fail(at, "type.global-initializer", "A global initializer must be compile-time known or contain only permitted address constants.");
                }
            }
            checkUninstantiatedConstantUses();
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                if (result.table[id].form == TypeForm::Function) {
                    auto closure = result.table[id];
                    closure.form = TypeForm::Closure;
                    result.table.intern(std::move(closure));
                }
                else if (result.table[id].form == TypeForm::Closure && cCompatible(id)) result.cClosures.insert(id);
            }
            // An address taken only in discarded arms does not expose the binding.
            // All instances have now recorded which arms they selected.
            for (std::size_t i = 0; i < defaultReads.size(); ++i) {
                const auto [at, binding] = defaultReads[i];
                if (addressExposed(binding)) rejectDefault(at);
            }
            for (const auto& d : guardDiagnostics) {
                if (
                    std::ranges::none_of(
                        result.diagnostics,
                        [&](const auto& other) {
                            return d.range.file == other.range.file
                                && d.range.begin == other.range.begin
                                && d.range.end == other.range.end
                                && d.code == other.code
                                && d.message == other.message
                                && d.context == other.context;
                        }
                    )
                ) result.diagnostics.push_back(d);
            }
            std::erase_if(result.diagnostics, [&](const Diagnostic& diagnostic) { return result.discarded(diagnostic.range); });
            // These diagnostics describe the discarded range itself.
            for (auto& warning : discardedWarnings) result.diagnostics.push_back(std::move(warning));
            for (auto& [site, diagnostic] : defaultDiagnostics)
                result.diagnostics.push_back(std::move(diagnostic));
            TypeChecker definitionEvaluation(index, names, interner, maxInstantiationDepth);
            std::optional<TypeChecker> definitionTypeEvaluation;
            GenericBodyChecks::check(index, names, interner, exposures,
                [&](FileID file, ExprID id) -> std::optional<bool> {
                    if (!definitionConditionInput(file, id, definitionEvaluation)) return {};
                    definitionEvaluation.prepareDefinitionEvaluation(file);
                    const auto actual = definitionEvaluation.constantExpression(file, id, fixedType(deferred));
                    const auto value = actual == error || !definitionEvaluation.result.diagnostics.empty()
                        ? std::nullopt : definitionEvaluation.knownCondition(file, id);
                    definitionEvaluation.result.diagnostics.clear();
                    return value;
                },
                [&](FileID file, ExprID callee, const Arguments& args) {
                    return definitionArgumentTypes(file, callee, args, definitionEvaluation);
                },
                [&](FileID file, TypeID left, TypeID right) {
                    if (!definitionTypeEvaluation) definitionTypeEvaluation.emplace(*this);
                    return definitionTypeEvaluation->equivalentDefinitionTypes(file, left, right);
                },
                [&](FileID file, TypeID written) -> std::optional<bool> {
                    if (!definitionTypeEvaluation) definitionTypeEvaluation.emplace(*this);
                    auto& checker = *definitionTypeEvaluation;
                    const auto before = checker.result.diagnostics.size();
                    std::optional<bool> implicit;
                    try {
                        const auto pack = std::exchange(checker.readingPackPattern, true);
                        const auto type = checker.type(file, written);
                        checker.readingPackPattern = pack;
                        if (checker.concreteType(type)) implicit = checker.duplication(type) == DupMode::Implicit;
                    } catch (const InstantiationLimit&) {
                        checker.readingPackPattern = false;
                    }
                    if (checker.result.diagnostics.size() != before) implicit.reset();
                    checker.result.diagnostics.resize(before);
                    return implicit;
                },
                [&](FileID file, ExprID id) {
                    if (!hasUnboundDefinitionOperands(file, id)) return std::vector<Diagnostic>{};
                    definitionEvaluation.prepareDefinitionEvaluation(file);
                    definitionEvaluation.expression(file, id);
                    auto issues = std::exchange(definitionEvaluation.result.diagnostics, {});
                    std::erase_if(issues, [](const Diagnostic& issue) {
                        return issue.code != "type.null-context" && issue.code != "type.initializer"
                            && issue.code != "type.binary-operator" && issue.code != "type.comparison";
                    });
                    return issues;
                }, result);
            if (definitions) {
                TypeChecker evaluation = *this;
                evaluation.checkDefinitions(*definitions);
            }
            return std::move(result);
        } catch (const InstantiationLimit& limit) {
            // Partially built instances cannot be lowered. Keep the source
            // index usable for navigation and the next editor snapshot.
            ProgramTypes stopped;
            stopped.stopped = true;
            stopped.diagnostics = std::move(result.diagnostics);
            stopped.diagnostics.push_back(limit.diagnostic);
            for (const auto& [file, input] : index.files)
                stopped.files[file].expressions.resize(input->ast.exprs.size());
            return stopped;
        }

    private:
        enum struct ControlKind { Loop, Statement, Value, PayloadlessHandler };
        struct ControlFrame {
            ControlKind kind;
            std::optional<SpelledName> label;
            ControlTarget target;
            Expected expected = fixedType(deferred);
            ID value = deferred;
            bool exits = false;
            std::vector<ExprID> values{};
            bool continues = false;
        };
        std::vector<ControlFrame> controls;

        struct FormatPieceArgument {
            SourceRange source;
            std::string literal;
            std::string spelling;
        };

        struct NormalizedCall {
            Arguments arguments;
            std::vector<FormatPieceArgument> pieces;
            std::vector<ExpansionFrame> frames{};
            std::vector<std::optional<ID>> actual{};
            inline std::optional<ID> checked(std::size_t index) const {
                return index < actual.size() ? actual[index] : std::nullopt;
            }

            inline void remember(std::size_t index, ID type) {
                actual.resize(arguments.items.size());
                actual[index] = type;
            }
        };

        struct RuntimeDistribution {
            ID signature = error;
            std::vector<std::size_t> slots;
            std::vector<std::size_t> parameterSlots;
            std::vector<std::optional<ID>> actual;
            std::vector<std::pair<std::size_t, ExprID>> defaults;
        };

        struct QualifiedOperatorTrial {
            bool viable = false;
            bool receiverMatches = false;
            bool operandError = false;
            ID failure = deferred;
            std::optional<Diagnostic> diagnostic{};
        };

        struct BranchChoice {
            std::optional<bool> known;
            bool pending = false;
        };

        inline std::optional<StaticAddress> staticPlace(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* mark = std::get_if<PostfixExpr>(&syntax); mark && interner.text(mark->operation) == "!")
                return staticPlace(file, mark->operand);
            if (const auto* member = std::get_if<MemberExpr>(&syntax); member && !member->dereference) {
                const auto* fields = membersOf(record(file, member->operand).type);
                const auto& selected = record(file, id).target;
                if (!fields || fields->enumeration || !selected) return {};
                const auto it = std::ranges::find_if(fields->fields, [&](const auto& f) { return f == *selected; });
                if (it == fields->fields.end()) return {};
                auto base = staticPlace(file, member->operand);
                if (base) {
                    const auto& field = fieldBinding(*it);
                    auto name = result.table.addressNames.at(*base) + "." + std::string(field.name ? interner.text(field.name->symbol) : std::string_view{"..."});
                    base->path.push_back(it - fields->fields.begin());
                    result.table.addressNames.try_emplace(*base, std::move(name));
                }
                return base;
            }
            if (const auto* item = std::get_if<IndexExpr>(&syntax); item && !item->slice) {
                const auto& container = result.table[record(file, item->operand).type];
                const auto position = record(file, item->index).constantBits;
                if (container.form != TypeForm::Array || !container.length || !position || *position >= *container.length) return {};
                auto base = staticPlace(file, item->operand);
                if (base) {
                    auto name = result.table.addressNames.at(*base) + "[" + std::to_string(*position) + "]";
                    base->path.push_back(*position);
                    result.table.addressNames.try_emplace(*base, std::move(name));
                }
                return base;
            }
            const auto* ref = identity(use(file, id));
            if (!ref || !std::holds_alternative<VariableDecl>(ast(ref->file).decls[ref->declaration.index].syntax)) return {};
            StaticAddress address{{ref->file, ref->declaration.index, ref->declarator}, result.table.valueType(declarationType(*ref))};
            const auto& declaration = std::get<VariableDecl>(syntaxOf(*ref));
            const auto& name = declaration.declarators[ref->declarator].name;
            result.table.addressNames.try_emplace(address, name ? interner.text(name->symbol) : std::string_view{"..."});
            return address;
        }

        inline ID expression(FileID file, ExprID id, Expected context = fixedType(deferred), bool exact = false, ExpressionUse use = ExpressionUse::Value) {
            const auto& node = ast(file).exprs[id.index];
            const auto at = node.source;
            const auto expected = result.table.valueType(context.type);
            // An operator nested in a contextual operand gets its type from its
            // own operands. Reuse its records while checking the outer operand
            // against each parameter. A trial owns its copy of these records.
            std::optional<OperatorOperandKey> key;
            if (operatorOperandRange && !evaluatingDefault && expected != error && at.file == operatorOperandRange->file
                && at.begin >= operatorOperandRange->begin && at.end <= operatorOperandRange->end) {
                const auto* call = std::get_if<CallExpr>(&node.syntax);
                const auto* path = call ? std::get_if<PathExpr>(&ast(file).exprs[ungroup(file, call->callee).index].syntax) : nullptr;
                if ((std::holds_alternative<BinaryExpr>(node.syntax) && !literals(file).matches(id))
                    || std::holds_alternative<ComparisonExpr>(node.syntax)
                    || (path && path->segment.operation && path->segment.operation->spelling)) {
                    key.emplace(file, id.index, currentID, expansionContext().path, use, wrapping, needConstant, shortCircuited, reachable);
                    auto found = checkedOperandOperators.find(*key);
                    if (found != checkedOperandOperators.end() && record(file, id).type == found->second)
                        return finishExpression(file, id, found->second, expected, exact, use);
                }
            }
            const auto firstDiagnostic = result.diagnostics.size();
            const auto firstExit = operandExits.size();
            auto& checked = record(file, id);
            checked.selectedBranch.reset();
            if (current) local.expressionPatterns.erase(patternSite(file, id.index));
            checked.constantValue.reset();
            checked.constantBits.reset();
            checked.unevaluatedConstant = false;
            const auto pattern = result.table.valueType(context.pattern);
            auto actual = expected == error || index.files.at(file)->hasError(at) ? error
                : infer(file, id, {expected, pattern, context.operandProbe, context.allowUntyped}, use);
            if (actual != error && childDiverges(file, node.syntax)) actual = result.table.primitive("^");
            const auto finished = finishExpression(file, id, actual, expected, exact, use);
            if (key && finished.index > inferred.index && finished == actual
                && std::ranges::all_of(operandExits | std::views::drop(firstExit), [&](const auto& target) {
                    return target && target->file == at.file && target->begin >= at.begin && target->end <= at.end;
                })
                && std::ranges::none_of(result.diagnostics | std::views::drop(firstDiagnostic),
                    [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; }))
                checkedOperandOperators.insert_or_assign(std::move(*key), actual);
            return finished;
        }

        inline std::optional<ID> probeOperand(FileID file, ExprID expr, ExpressionUse use = ExpressionUse::Value) {
            const bool previous = std::exchange(operandNeedsContext, false);
            const auto firstDiagnostic = result.diagnostics.size();
            const auto actual = expression(file, expr, {deferred, deferred, true}, false, use);
            const bool needsContext = std::exchange(operandNeedsContext, previous);
            if (needsContext && actual != error) {
                // A branch condition can fail even when its arms need the operand context.
                if (std::ranges::any_of(result.diagnostics | std::views::drop(firstDiagnostic),
                    [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; })) return error;
                return {};
            }
            return actual;
        }

        inline ID checkOperatorOperand(FileID file, ExprID expr, std::optional<ID> actual, ID want, ExpressionUse use) {
            if (!actual) return expression(file, expr, fixedType(want), true, use);
            const auto& checked = record(file, expr);
            if (checked.type == *actual && checked.expected == result.table.valueType(want)) return *actual;
            return finish(file, expr, *actual, want, true);
        }

        inline ID knownOperatorSignature(DeclarationRef ref, ID owner) {
            if (auto it = result.operatorInstances.find({ref.file, ref.declaration.index, owner}); it != result.operatorInstances.end())
                return result.instances[it->second].signature;
            if (auto it = result.operatorSignatures.find({ref.file, ref.declaration.index}); it != result.operatorSignatures.end()
                && ownerType(ref.file, ref.declaration) == owner) return it->second;
            return deferred;
        }

        inline bool hasPointerArithmetic(ID pointer) {
            const auto element = result.table[pointer].parts.front();
            if (result.table.pointedTrait(pointer) != deferred || incompleteCType(element) || genericDeclaration(result.table.valueType(element)))
                return false;
            std::set<ID> visiting;
            return !zeroSize(element, visiting);
        }

        inline bool binaryBuiltinOperands(std::string_view op, ID left, ID right) {
            const auto& a = result.table[left];
            const auto& b = result.table[right];
            if (left == deferred || right == deferred || a.form == TypeForm::Parameter || b.form == TypeForm::Parameter) return true;
            if (op == "<<" || op == ">>") return integerType(left) && integerType(right) && b.name.starts_with('u');
            if (op == "+" || op == "-") {
                const auto offset = [&](ID id) {
                    return integerType(id) && TypeTable::width(result.table[id].name) <= TypeTable::width(result.table[result.table.primitive("usize")].name);
                };
                if (a.form == TypeForm::Pointer)
                    return (offset(right) || (op == "-" && left == right)) && hasPointerArithmetic(left);
                if (b.form == TypeForm::Pointer) return op == "+" && offset(left) && hasPointerArithmetic(right);
            }
            if (a.form != TypeForm::Primitive || b.form != TypeForm::Primitive) return false;
            if (op == "%" || op == "&" || op == "|" || op == "^") {
                if (!integerType(left) || !integerType(right)) return false;
            }
            else if (!TypeTable::width(a.name) || !TypeTable::width(b.name)) return false;
            return result.table.accepts(left, right, false) || result.table.accepts(right, left, false);
        }

        inline bool binaryBuiltinArgument(FileID file, ID owner, std::string_view op, std::size_t receiver, const BinaryOperand& other) {
            if (!builtinOperator(owner, op, 2)) return false;
            const auto accepts = [&](TypeChecker& checker, ID actual) {
                return actual != error && checker.binaryBuiltinOperands(op, receiver ? actual : owner, receiver ? owner : actual);
            };
            if (other.type) return accepts(*this, *other.type);
            if (other.numberLiteral) {
                return withOperand(other, [&] {
                    const auto& type = result.table[owner];
                    auto numbers = literals(file);
                    if (type.form == TypeForm::Pointer) {
                        return (op == "+" || !receiver) && (numbers.fits(other.expression, result.table.primitive("usize"))
                            || numbers.fits(other.expression, result.table.primitive("isize"))) && hasPointerArithmetic(owner);
                    }
                    if (op == "<<" || op == ">>") {
                        if (receiver && !type.name.starts_with('u')) return false;
                        if (!receiver) return numbers.fits(other.expression, result.table.primitive("u" + std::to_string(TypeTable::width(type.name))));
                    }
                    return numbers.fits(other.expression, owner);
                });
            }
            const auto kind = argumentKind(file, other.expression);
            if (kind == ArgumentKind::Contextual || kind == ArgumentKind::Quoted) return false;
            return checkingTrial([&](TypeChecker& trial) {
                return trial.withOperand(other, [&] { return accepts(trial, trial.expression(file, other.expression)); });
            });
        }

        inline OperatorMatch lookupBinaryOperator(FileID file, SourceRange at, ID owner, std::string_view op, std::size_t receiver,
            const BinaryOperand& other) {
            return lookupOperator(at, owner, op, 2, receiver, {}, deferred, binaryBuiltinArgument(file, owner, op, receiver, other));
        }

        inline ID binaryOperatorForm(FileID file, ExprID id, std::string_view op, const BinaryOperand& self, const BinaryOperand& other,
            std::size_t receiver, ArgumentFailure& rejected, bool& foundForm, std::optional<OperatorMatch> candidate) {
            const auto owner = self.type ? *self.type : withOperand(self, [&] { return expression(file, self.expression); });
            if (owner.index <= inferred.index) return owner;
            const auto at = ast(file).exprs[id.index].source;
            auto match = candidate ? *candidate : lookupBinaryOperator(file, at, owner, op, receiver, other);
            foundForm = match.ref.has_value() || match.ambiguous;
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
            if (!match.ref) return deferred;
            const bool generic = operatorDecl(*match.ref).comptimeParameters.has_value();
            const auto sig = selectOperator(file, id, match, owner, receiver, other.expression, other.type.value_or(deferred),
                &rejected, nullptr, deferred, nullptr, other.expansion);
            if (sig.index <= inferred.index) return sig;
            if (!generic) {
                const auto want = result.table[sig].parts[receiver ? 1 : 2];
                if (withOperand(other, [&] { return checkOperatorOperand(file, other.expression, other.type, want, ExpressionUse::Value); }) == error)
                    return error;
            }
            record(file, id).target = match.ref;
            record(file, id).instance = match.instance;
            return result.table[sig].parts.front();
        }

        inline std::optional<ID> binaryOverload(FileID file, ExprID id, std::string_view op, const BinaryOperand& left,
            const BinaryOperand& right, std::optional<Diagnostic>& rejected) {
            const auto at = ast(file).exprs[id.index].source;
            for (std::size_t receiver = 0; receiver < 2; ++receiver) {
                const auto& self = receiver ? right : left;
                const auto& other = receiver ? left : right;
                if (self.numberLiteral || self.type == deferred) continue;
                std::optional<OperatorMatch> candidate;
                if (self.type) {
                    const auto match = lookupBinaryOperator(file, at, *self.type, op, receiver, other);
                    if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this operator form.");
                    if (!match.ref) continue;
                    const auto sig = knownOperatorSignature(*match.ref, *self.type);
                    if (sig.index > inferred.index && !operatorDecl(*match.ref).comptimeParameters) {
                        const auto want = result.table[sig].parts[receiver ? 1 : 2];
                        const auto fits = other.type ? std::optional{result.table.accepts(want, *other.type, true)
                            || (checkingDefinitions && matchDependentArrays(result.table.valueType(want), *other.type))}
                            : withOperand(other, [&] { return compatibleLiteral(file, other.expression, want, false); });
                        if (other.type && fits == false) continue;
                        if (fits == true) {
                            ArgumentFailure unused;
                            bool foundForm = false;
                            return binaryOperatorForm(file, id, op, self, other, receiver, unused, foundForm, match);
                        }
                    }
                    candidate = match;
                }
                auto [viable, diagnostic] = checkingTrial([&](TypeChecker& trial) {
                    ArgumentFailure failure;
                    bool foundForm = false;
                    const auto type = trial.binaryOperatorForm(file, id, op, self, other, receiver, failure, foundForm, candidate);
                    if (failure.parameter) trial.argumentFailure(at, failure);
                    const auto& diagnostics = trial.result.diagnostics;
                    const auto issue = std::ranges::find(diagnostics, DiagnosticSeverity::Error, &Diagnostic::severity);
                    return std::pair{type.index > inferred.index && issue == diagnostics.end(),
                        !foundForm || issue == diagnostics.end() ? std::nullopt : std::optional{*issue}};
                });
                if (viable) {
                    ArgumentFailure unused;
                    bool foundForm = false;
                    return binaryOperatorForm(file, id, op, self, other, receiver, unused, foundForm, candidate);
                }
                if (diagnostic && diagnostic->code == "type.declaration-condition") return fail(std::move(*diagnostic));
                if (!rejected && diagnostic && (!other.type || diagnostic->code == "type.constraint" || diagnostic->code == "type.deduction-missing"
                    || diagnostic->code == "type.ambiguous-operator" || diagnostic->code == "type.deduction-conflict"))
                    rejected = std::move(diagnostic);
            }
            return {};
        }

        inline ID condition(FileID file, ExprID expr, ID actual) {
            if (actual == error || actual == deferred) return actual;
            const auto& shape = result.table[actual];
            if (shape.name == "^" || shape.name == "bool" || shape.form == TypeForm::Nullable || shape.form == TypeForm::TraitImplementation) return result.table.primitive("bool");
            if (const auto* members = membersOf(actual)) {
                if (auto op = ownOperator(actual, "if")) {
                    OperatorMatch match{op};
                    const auto sig = selectOperator(file, expr, match, actual, 0);
                    if (sig == deferred || sig == error) return sig;
                    record(file, expr).condition = op;
                    record(file, expr).conditionInstance = match.instance;
                    return result.table.primitive("bool");
                }
                if (!members->completeBody || !concreteType(actual)) return deferred;
            }
            if (shape.form == TypeForm::Parameter) return deferred;
            return fail(ast(file).exprs[expr.index].source, "type.condition", "A condition requires a value with `op if`.");
        }

        inline ID conversion(FileID file, ExprID id, const ConversionExpr& cast, Expected expected) {
            auto target = type(file, cast.target);
            const bool inferTarget = target == inferred;
            const auto at = ast(file).exprs[id.index].source;
            if (target == inferred) {
                if (expected.type == inferred || expected.type == deferred) return fail(at, "type.cast-target", "The context must determine the target of `as auto`.");
                target = expected.type;
            }
            if (result.table.inferredArray(target)) return fail(at, "type.array-length", "A cast target needs fixed array lengths.");
            if (result.table[target].form == TypeForm::Mutable)
                return fail(at, "type.cast-mutability", "Choose binding mutability in the declaration.");
            const auto source = expression(file, cast.operand, fixedType(literals(file).matches(cast.operand) ? target : deferred));
            if (source == error || target == error) return error;
            if (source == deferred || target == deferred) return deferred;
            if (result.table[source].name == "^") return source;
            // An instantiation can make unrelated type expressions equal.
            // Compare the types before substituting the enclosing arguments.
            const auto pattern = inferTarget ? expected.pattern : writtenPattern(file, cast.target, target);
            if (current) local.expressionPatterns[patternSite(file, id.index)] = pattern;
            if (source == target && !literals(file).matches(cast.operand)
                && knownTypePattern(pattern) && expressionPattern(file, cast.operand) == pattern)
                result.diagnostics.push_back({"type.redundant-cast", "This value already has the target type.", at, {}, DiagnosticSeverity::Warning});
            const auto& from = result.table[source];
            const auto& to = result.table[target];
            if (result.table.sameShape(source, target)) {
                record(file, id).constantBits = record(file, cast.operand).constantBits;
                record(file, id).unevaluatedConstant = record(file, cast.operand).unevaluatedConstant;
                return target;
            }
            if (TypeTable::width(from.name) && TypeTable::width(to.name)) {
                if (const auto bits = record(file, cast.operand).constantBits)
                    record(file, id).constantBits = result.table.convertBits(*bits, source, target);
                record(file, id).unevaluatedConstant = record(file, cast.operand).unevaluatedConstant;
                return target;
            }
            const auto pointee = [&](ID value) -> std::optional<ID> {
                if (result.table[value].form == TypeForm::Nullable) value = result.table[value].parts.front();
                if (result.table[value].form == TypeForm::Pointer) return result.table[value].parts.front();
                return {};
            };
            const auto a = pointee(source), b = pointee(target);
            const auto unit = result.table.primitive("void");
            if (a && to.name == "usize") return target;
            if (b && *b == unit && to.form == TypeForm::Nullable && from.name == "usize") return target;
            if (const auto trait = result.table.pointedTrait(target); trait != deferred) {
                if (
                    !a
                    || from.form != to.form
                    || (result.table[*a].form == TypeForm::Mutable) != (result.table[*b].form == TypeForm::Mutable)
                    || *a == unit
                    || !dispatchTable(result.table.valueType(*a), trait, at)
                )
                    return fail(at, "type.trait-cast", "A trait pointer needs a pointer to an implementing type with the same mutability and nullability.");
                return target;
            }
            if (a && b && from.form == to.form && (*a == unit || *b == unit)) return target;
            if (from.form == TypeForm::Closure && to.form == TypeForm::Function && from.parts == to.parts && from.transfers == to.transfers) {
                setConstant(file, id, knownValue(file, cast.operand, target));
                return target;
            }
            if (from.form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be converted by an operator.");
            auto match = lookupOperator(at, source, {}, 1, 0, {}, target);
            if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this conversion.");
            if (match.ref) {
                const auto sig = selectOperator(file, id, match, source, 0);
                if (sig == deferred || sig == error) return sig;
                record(file, id).target = match.ref;
                record(file, id).instance = match.instance;
                return target;
            }
            if (needsTypeInformation(source) || !concreteType(target)) return deferred;
            return fail(at, "type.cast", "Cannot convert " + diagnosticCode(result.table.spelling(source)) + " to " + diagnosticCode(result.table.spelling(target)) + " with `as`.");
        }

        inline bool zeroSize(ID id, std::set<ID>& visiting) {
            id = result.table.valueType(id);
            const auto& shape = result.table[id];
            if (shape.name == "void") return true;
            if (shape.form == TypeForm::Array) return shape.length == 0 || zeroSize(shape.parts.front(), visiting);
            if (shape.form != TypeForm::Nominal || !concreteType(id)) return false;
            for (auto parent : visiting)
                if (result.table[parent].declaration == shape.declaration && !hasTypeArgument(parent, id)) return false;
            const auto layout = layoutMembers(id);
            if (!layout || (layout->tag && result.table[*layout->tag].name != "void")) return false;
            visiting.insert(id);
            const bool empty = std::ranges::all_of(layout->elements, [&](ID element) { return zeroSize(element, visiting); });
            visiting.erase(id);
            return empty;
        }

        inline ID pointerAccess(ID pointer, SourceRange at) {
            if (result.table[pointer].form == TypeForm::Nullable)
                return fail(at, "type.nullable-pointer", "Unwrap the nullable pointer before accessing its elements.");
            const auto element = result.table[pointer].parts.front();
            if (result.table.pointedTrait(pointer) != deferred) return fail(at, "type.pointer-size", "A trait pointer has no fixed element size.");
            if (valueTypeAt(element, at) == error) return error;
            std::set<ID> visiting;
            return zeroSize(element, visiting) ? fail(at, "type.pointer-size", "Pointer arithmetic needs a nonzero element size.") : element;
        }

        inline ID binaryType(FileID file, ExprID id, ExprID lhs, ExprID rhs, std::string_view op, std::optional<ID> placeType = {},
            const ExpansionFrame* leftFrame = nullptr) {
            const auto inLeft = [&](auto action) -> decltype(auto) { return leftFrame ? inExpansion(*leftFrame, action) : action(); };
            if (op == "&&" || op == "||") {
                const auto left = placeType ? *placeType : inLeft([&] { return condition(file, lhs, expression(file, lhs)); });
                const auto a = inLeft([&] { return knownCondition(file, lhs); });
                const bool decisive = a && *a != (op == "&&");
                const auto right = [&] {
                    struct Restore {
                        bool& field;
                        bool previous;
                        ~Restore() { field = previous; }
                    } restore{shortCircuited, std::exchange(shortCircuited, shortCircuited || (leftFrame && decisive))};
                    return condition(file, rhs, expression(file, rhs));
                }();
                if (left == error || right == error) return error;
                if (leftFrame && (left == deferred || right == deferred)) return deferred;
                const auto b = knownCondition(file, rhs);
                const auto unevaluated = [&](ExprID expr) {
                    const auto& checked = record(file, expr);
                    return !checked.condition && checked.unevaluatedConstant;
                };
                if (a && b) record(file, id).constantBits = op == "&&" ? *a && *b : *a || *b;
                else if (decisive && unevaluated(rhs)) record(file, id).constantBits = a;
                else if ((a || inLeft([&] { return unevaluated(lhs); })) && (b || unevaluated(rhs)))
                    record(file, id).unevaluatedConstant = true;
                return result.table.primitive("bool");
            }
            const OperatorOperandScope reuse{*this, ast(file).exprs[id.index].source};
            const bool leftLiteral = !placeType && inLeft([&] { return literals(file).matches(lhs); });
            const bool rightLiteral = literals(file).matches(rhs);
            const auto lhsType = placeType ? placeType : leftLiteral ? std::nullopt : inLeft([&] { return probeOperand(file, lhs); });
            const auto rhsType = rightLiteral ? std::nullopt : probeOperand(file, rhs);
            if (lhsType == error || rhsType == error) return error;
            const auto diverges = [&](std::optional<ID> type) { return type && result.table[*type].name == "^"; };
            const auto traitObject = [&](std::optional<ID> type) { return type && result.table[*type].form == TypeForm::TraitImplementation; };
            if (diverges(lhsType) || diverges(rhsType)) return result.table.primitive("^");
            if (traitObject(lhsType) || traitObject(rhsType))
                return fail(ast(file).exprs[id.index].source, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            std::optional<Diagnostic> rejected;
            if (auto value = binaryOverload(file, id, op, {lhs, lhsType, leftFrame, leftLiteral}, {rhs, rhsType, nullptr, rightLiteral}, rejected))
                return *value;
            if (rejected) return fail(std::move(*rejected));
            auto left = lhsType ? *lhsType : leftLiteral ? deferred : inLeft([&] { return expression(file, lhs, unboundOperand()); });
            auto right = rhsType ? *rhsType : rightLiteral ? deferred : expression(file, rhs, unboundOperand());
            if (left == error || right == error) return error;
            if (diverges(left) || diverges(right)) return result.table.primitive("^");
            if (traitObject(left) || traitObject(right))
                return fail(ast(file).exprs[id.index].source, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            const auto noOperator = [&](SourceRange at) {
                auto message = "Operator " + diagnosticCode(op) + " is not defined for these operands";
                if (left.index > inferred.index && right.index > inferred.index) {
                    message = "Operator " + diagnosticCode(op) + " is not defined for " + diagnosticCode(result.table.spelling(left))
                        + " and " + diagnosticCode(result.table.spelling(right));
                }
                return fail(at, "type.binary-operator", message + ".");
            };
            const auto at = ast(file).exprs[id.index].source;
            if ((left == deferred && !leftLiteral) || (right == deferred && !rightLiteral)) {
                if (lhsType == deferred || rhsType == deferred || (left != deferred && !concreteType(left))
                    || (right != deferred && !concreteType(right))) return deferred;
                return noOperator(at);
            }
            const auto known = leftLiteral ? right : left;
            const auto pointerLike = [&](ID value) {
                const auto& shape = result.table[value];
                return shape.form == TypeForm::Pointer || (shape.form == TypeForm::Nullable && result.table[shape.parts.front()].form == TypeForm::Pointer);
            };
            if ((pointerLike(left) || pointerLike(right)) && (op == "+" || op == "-")) {
                if (leftLiteral) left = inLeft([&] { return expression(file, lhs); });
                if (rightLiteral) right = expression(file, rhs);
                const auto ptr = pointerLike(left) ? left : right;
                if (pointerAccess(ptr, ast(file).exprs[lhs.index].source) == error) return error;
                if (left == right && op == "-") return result.table.primitive("isize");
                auto offset = pointerLike(left) ? right : left;
                if (integerType(offset) && (pointerLike(left) || op == "+")) {
                    const auto offsetID = pointerLike(left) ? rhs : lhs;
                    if (!(pointerLike(left) ? pointerOffset(file, offsetID, offset) : inLeft([&] { return pointerOffset(file, offsetID, offset); }))) return error;
                    return ptr;
                }
                if (offset == deferred || offset == error) return offset;
                return fail(ast(file).exprs[rhs.index].source, "type.pointer-offset", "Use an integer offset or subtract pointers of the same type.");
            }
            if (known == deferred) return noOperator(at);
            if (result.table[known].form != TypeForm::Primitive || !TypeTable::width(result.table[known].name)) {
                if (!concreteType(known) || (membersOf(known) && !membersOf(known)->completeBody)) return deferred;
                return noOperator(at);
            }
            if (op == "<<" || op == ">>") {
                if (leftLiteral) left = inLeft([&] { return expression(file, lhs, fixedType(known)); });
                if (result.table[left].name.starts_with('f')) return fail(ast(file).exprs[lhs.index].source, "type.literal-integer", "The shifted operand must be an integer.");
                if (rightLiteral) right = expression(file, rhs, fixedType(result.table.primitive("u" + std::to_string(TypeTable::width(result.table[left].name)))));
                if (left == error || right == error) return error;
                if (right == deferred) return deferred;
                if (!result.table[right].name.starts_with('u')) return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "A typed shift count must be unsigned.");
                const auto count = record(file, rhs).constantBits;
                if (!wrapping && count && *count >= TypeTable::width(result.table[left].name)) {
                    if (shortCircuited && constantNumber(inLeft([&]() -> const TypedExpression& { return record(file, lhs); }))) {
                        record(file, id).unevaluatedConstant = true;
                        return left;
                    }
                    return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "The shift count must be smaller than the operand width.");
                }
                return foldedBinary(file, id, inLeft([&]() -> const TypedExpression& { return record(file, lhs); }), rhs, op, left);
            }
            if (op != "+" && op != "-" && op != "*" && op != "/" && op != "%" && op != "&" && op != "|" && op != "^") return deferred;
            if (leftLiteral) left = inLeft([&] { return expression(file, lhs, fixedType(known)); });
            if (rightLiteral) right = expression(file, rhs, fixedType(known));
            if (left == error || right == error) return error;
            if (left == deferred || right == deferred) return deferred;
            if (result.table[right].form != TypeForm::Primitive || !TypeTable::width(result.table[right].name)) {
                if (!concreteType(right) || (membersOf(right) && !membersOf(right)->completeBody)) return deferred;
                return noOperator(ast(file).exprs[rhs.index].source);
            }
            if ((op == "%" || op == "&" || op == "|" || op == "^") && (result.table[left].name.starts_with('f') || result.table[right].name.starts_with('f')))
                return fail(ast(file).exprs[rhs.index].source, "type.literal-integer", "This operator requires integer operands.");
            if (result.table.accepts(left, right, false)) {
                finish(file, rhs, right, left, false);
                return foldedBinary(file, id, inLeft([&]() -> const TypedExpression& { return record(file, lhs); }), rhs, op, left);
            }
            if (result.table.accepts(right, left, false)) {
                inLeft([&] { return finish(file, lhs, left, right, false); });
                return foldedBinary(file, id, inLeft([&]() -> const TypedExpression& { return record(file, lhs); }), rhs, op, right);
            }
            return fail(ast(file).exprs[rhs.index].source, "type.mismatch", "These numeric operands have no common type.");
        }

        // Holes and reflection items can be valid before their value or layout is available.
        inline bool pendingConstant(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            const auto* name = use(file, id);
            const auto& checked = record(file, id);
            if (validatingDefault() && std::holds_alternative<TraitQueryExpr>(syntax)) return true;
            if (checked.layoutType || checked.builtin == "comptime-value" || (name && name->target.kind == "reflection")) return true;
            const auto pendingOperands = [&](ExprID left, ExprID right) {
                bool pending = false;
                for (auto operand : {left, right}) {
                    const auto value = knownValue(file, operand, deferred);
                    if (value != deferred) {
                        if (needsRelocation(value)) return false;
                    } else {
                        if (!pendingConstant(file, operand)) return false;
                        pending = true;
                    }
                }
                return pending;
            };
            if (checked.selectedBranch) return pendingConstant(file, *checked.selectedBranch);
            if (const auto* op = std::get_if<BinaryExpr>(&syntax))
                return !checked.target && pendingOperands(op->left, op->right);
            if (const auto* op = std::get_if<PrefixExpr>(&syntax)) {
                const auto word = interner.text(op->operation);
                return (word == "+" || word == "-" || word == "!" || word == "~") && !checked.target && pendingConstant(file, op->operand);
            }
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return pendingConstant(file, cast->operand);
            if (name && name->target.kind == "variant" && checked.type == deferred)
                if (const auto* ref = identity(name)) return !variantItem(*ref).payload;
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) return init->hole.has_value();
            if (const auto* make = std::get_if<ConstructionExpr>(&syntax)) return pendingConstant(file, make->initializer);
            if (const auto* compare = std::get_if<ComparisonExpr>(&syntax)) {
                const auto denotesType = [&](TypeOrExpr operand) {
                    auto expr = std::get_if<ExprID>(&operand);
                    return !expr || namesType(file, *expr);
                };
                if (denotesType(compare->left) && denotesType(compare->right)) return true;
                const auto* left = std::get_if<ExprID>(&compare->left);
                const auto* right = std::get_if<ExprID>(&compare->right);
                return left && right && !checked.target && !checked.equalityOperator && pendingOperands(*left, *right);
            }
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto target = ungroup(file, call->callee);
                const auto ready = [&](ExprID arg) {
                    return knownValue(file, arg, deferred) != deferred || pendingConstant(file, arg);
                };
                if (checked.builtin == "toBits")
                    if (const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[target.index].syntax))
                        return !member->dereference && ready(member->operand);
                if (checked.builtin == "fromBits" || checked.builtin == "toBits")
                    return checked.arguments && checked.arguments->size() == 1 && ready(checked.arguments->front().value);
                const auto* callee = use(file, target);
                if (!callee || callee->target.kind != "reflection" || !callee->name || interner.text(*callee->name) != "tag_of") return false;
                return std::ranges::all_of(call->arguments.items, [&](const auto& arg) { return arg.value && ready(*arg.value); });
            }
            return false;
        }

        // Diagnose unconditional runtime inputs even when a constant is never instantiated.
        inline bool runtimeInput(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto target = ungroup(file, call->callee);
                const auto& checked = record(file, id);
                if (checked.builtin == "toBits")
                    if (const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[target.index].syntax))
                        return member->dereference || runtimeInput(file, member->operand);
                if (checked.builtin == "fromBits" || checked.builtin == "toBits")
                    return std::ranges::any_of(call->arguments.items, [&](const auto& arg) { return arg.value && runtimeInput(file, *arg.value); });
                const auto* callee = use(file, target);
                return callee
                    && (
                        callee->target.kind == "FunctionDecl"
                        || callee->target.kind == "method"
                        || callee->target.kind == "variable"
                        || callee->target.kind == "parameter"
                    );
            }
            if (const auto* op = std::get_if<BinaryExpr>(&syntax)) return runtimeInput(file, op->left) || runtimeInput(file, op->right);
            if (const auto* op = std::get_if<ComparisonExpr>(&syntax)) {
                const auto runtime = [&](TypeOrExpr operand) {
                    const auto* e = std::get_if<ExprID>(&operand);
                    return e && runtimeInput(file, *e);
                };
                return runtime(op->left) || runtime(op->right);
            }
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                if (runtimeInput(file, branch->head.condition)) return true;
                const auto* yes = std::get_if<ExprID>(&branch->thenBranch);
                const auto* no = std::get_if<ExprID>(&branch->otherwise);
                if (!yes || !no) return true;
                const auto* test = use(file, ungroup(file, branch->head.condition));
                if (test && test->target.kind == "literal" && test->name)
                    return runtimeInput(file, interner.text(*test->name) == "true" ? *yes : *no);
                return runtimeInput(file, *yes) && runtimeInput(file, *no);
            }
            if (const auto* lambda = std::get_if<LambdaExpr>(&syntax)) return !lambda->captures.items.empty();
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return runtimeInput(file, cast->operand);
            if (const auto* op = std::get_if<PrefixExpr>(&syntax))
                return interner.text(op->operation) == "*" || interner.text(op->operation) == "&" || runtimeInput(file, op->operand);
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) return member->dereference || runtimeInput(file, member->operand);
            if (const auto* item = std::get_if<IndexExpr>(&syntax)) return runtimeInput(file, item->operand) || runtimeInput(file, item->index);
            if (const auto* make = std::get_if<ConstructionExpr>(&syntax)) return runtimeInput(file, make->initializer);
            if (const auto* init = std::get_if<InitializerExpr>(&syntax))
                return std::ranges::any_of(init->items, [&](const auto& item) { return item.value && runtimeInput(file, *item.value); });
            const auto* name = use(file, id);
            if (!name) return false;
            if (const auto* ref = identity(name)) {
                if (const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax)) {
                    if (vars->declarators[ref->declarator].comptimeParameters) return false;
                    return index.cImports.external(*ref)
                        || result.table[declarationType(*ref)].form == TypeForm::Mutable
                        || (name->target.binding && addressExposed({ref->file, name->target.binding->begin}));
                }
            }
            if (name->target.kind == "variable" && name->target.status == NameStatus::Local) return bindingValue(*name) == deferred;
            return name->target.kind == "parameter" || name->target.kind == "receiver" || name->target.kind == "capture";
        }

        inline ID constantInstance(FileID file, ExprID id, DeclarationRef ref) {
            const auto at = ast(file).exprs[id.index].source;
            const auto* args = typeArguments(file, id);
            if (!args) return fail(at, "type.constant-arguments", "Supply the arguments of this parametric constant.");
            const auto& definition = ast(ref.file).decls[ref.declaration.index];
            const auto& vars = std::get<VariableDecl>(definition.syntax);
            const auto& item = vars.declarators[ref.declarator];
            const auto& params = *item.comptimeParameters;
            const Site site{ref.file, item.name->at.source.begin};
            const auto generic = parameterPattern({ref.file, ref.declaration.index}, params);
            if (!generic) return deferred;
            std::vector<ID> arguments(params.items.size(), deferred);
            std::vector<bool> supplied(arguments.size());
            if (auto issue = explicitArguments(file, *args, params, *generic, arguments, supplied)) return *issue;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                if (arguments[i] != deferred) continue;
                if (params.items[i].defaults.empty() && !params.items[i].pack)
                    return fail(at, "type.constant-arguments", "Supply the missing compile-time argument.");
                arguments[i] = defaultArgument(params, *generic, arguments, i);
                if (arguments[i].index <= inferred.index) return arguments[i];
            }
            const auto lexical = environment(definition.source, ref.declaration);
            const std::optional<std::size_t> parent = lexical.instance ? std::optional{lexical.id} : std::nullopt;
            if (!std::ranges::all_of(arguments, [&](ID argument) { return concreteType(argument); })) return deferred;
            auto [cached, fresh] = constantInstances.try_emplace({site, parent, arguments});
            if (fresh) {
                // A failed constant has a cache slot of its own. Propagate
                // the error through its callers and keep checking other uses.
                if (auto limit = evaluationLimit(constantUse.value_or(at))) {
                    cached->second.value = fail(std::move(*limit));
                    return error;
                }
                const auto outerUse = constantUse;
                if (!constantUse) constantUse = at;
                auto callerScope = std::exchange(local, {});
                constantCallers.push_back({current, currentID, &callerScope});
                const auto savedSlot = std::exchange(constantSlot, ref.declarator);
                currentID = result.instances.size();
                cached->second.index = currentID;
                current = &result.instances.emplace_back(FunctionInstance{definition.source, ref.declaration, arguments, {}, parent});
                if (lexical.instance) current->owner = lexical.instance->owner;
                for (std::size_t i = 0; i < arguments.size(); ++i) bind(params.items[i].name, fixedType(arguments[i]));
                const auto want = valueTypeAt(type(ref.file, vars.type), ast(ref.file).types[vars.type.index].source);
                const auto actual = constantExpression(ref.file, item.initializer, {want, writtenPattern(ref.file, vars.type, want)});
                auto value = knownValue(ref.file, item.initializer, want);
                if (actual == error || want == error) value = error;
                else if (value == deferred ? !pendingConstant(ref.file, item.initializer) : needsRelocation(value))
                    value = invalidConstantInitializer(ast(ref.file).exprs[item.initializer.index].source);
                cached->second.value = value;
                current->signature = value.index <= inferred.index ? value : result.table[value].parts.front();
                current = constantCallers.back().instance;
                currentID = constantCallers.back().id;
                constantCallers.pop_back();
                local = std::move(callerScope);
                constantSlot = savedSlot;
                constantUse = outerUse;
            }
            if (!cached->second.value) return fail(constantUse.value_or(at), "type.constant-cycle", "This parametric constant depends on the same instantiation.");
            const auto value = *cached->second.value;
            if (value == deferred) {
                record(file, id).builtin = "comptime-value";
                return deferred;
            }
            if (value == error) return error;
            setConstant(file, id, value);
            record(file, id).constantInstance = cached->second.index;
            record(file, id).builtin = "comptime-value";
            return result.table[value].parts.front();
        }

        inline ID bindingValue(const NameUse& use) {
            if (!use.target.binding) return deferred;
            const auto at = *use.target.binding;
            const Site site{at.file, at.begin};
            const auto* ref = identity(&use);
            if (ref && evaluatingDefault && evaluatingDefault->contains(use.range)) {
                if (const auto found = exposures.find(site); found != exposures.end()) {
                    // Taking an address for a compile-time argument does not read the stored value.
                    for (auto place : found->second)
                        if (place.file == use.range.file && place.begin <= use.range.begin && use.range.end <= place.end) return deferred;
                    defaultReads.emplace_back(evaluatingDefault->expression, site);
                }
            }
            else if (addressExposed(site)) return deferred;
            if (const auto param = valueBinding(&use); result.table[param].form == TypeForm::ValueArgument) return param;
            if (!ref) {
                const auto it = constantsByBinding.find({environment(at).instance, site});
                return it == constantsByBinding.end() ? deferred : it->second;
            }
            const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
            if (!vars || index.cImports.external(*ref)) return deferred;
            const auto declared = declarationType(*ref);
            if (declared.index <= inferred.index || result.table[declared].form == TypeForm::Mutable) return deferred;
            const auto init = vars->declarators[ref->declarator].initializer;
            if (needConstant && global.initialized.insert({ref->file, ref->declaration.index, ref->declarator}).second)
                expression(ref->file, init, {declared, writtenPattern(ref->file, vars->type, declared)});
            const auto value = knownValue(ref->file, init, declared);
            return value != deferred && !needsRelocation(value) ? value : deferred;
        }

        inline ID initializer(FileID file, ExprID id, const InitializerExpr& init, Expected context) {
            const auto expected = context.type;
            const auto at = ast(file).exprs[id.index].source;
            record(file, id).shorthands.clear();
            if (init.hole || expected == error) return expected;
            if (valueTypeAt(expected, at) == error) return error;
            const auto& shape = result.table[expected];
            const auto* members = membersOf(expected);
            if (members && !members->complete && shape.parts.empty()) return expected;
            if (members && members->enumeration) {
                if (init.named && init.items.empty() && enumTag(*members) == result.table.primitive("void")) return expected;
                return fail(at, "type.enum-initializer", "Construct an enum with one of its variants.");
            }
            if (!members && shape.form != TypeForm::Array) {
                if ((expected == deferred && (context.allowUntyped || evaluatingDefault)) || shape.form == TypeForm::Parameter) return deferred;
                return fail(at, "type.initializer", "An initializer list requires a known compound or array type.");
            }
            if (init.named && !members) return fail(at, "type.array-initializer", "Use a positional initializer for an array.");
            if (!init.named && members && !members->positional)
                return fail(at, "type.positional-initializer", "This type requires named field initializers.");
            std::vector<std::pair<InitializerItem, ExpansionFrame>> initializers;
            for (const auto& item : init.items) {
                if (!item.expansion) initializers.emplace_back(item, expansionContext());
                else {
                    if (!item.value || init.named) return fail(item.at.source, "type.pack-expansion", "A pack expansion requires a positional initializer.");
                    const auto before = result.diagnostics.size();
                    const auto frames = expand(item.at.source);
                    if (!frames) return before == result.diagnostics.size() ? deferred : error;
                    for (const auto& frame : *frames) initializers.emplace_back(item, frame);
                }
            }
            auto& lowered = record(file, id).initializers;
            lowered.emplace();
            for (const auto& [item, frame] : initializers) lowered->emplace_back(item, frame.path);
            std::set<Site> supplied;
            std::vector<std::uint64_t> counts;
            std::uint64_t explicitCount = 0;
            std::optional<std::uint64_t> capacity = members ? std::optional<std::uint64_t>{members->fields.size()} : shape.length;
            for (const auto& [item, frame] : initializers) {
                std::uint64_t count = item.spread ? 0 : 1;
                if (item.repeat) {
                    if (expression(file, *item.repeat, fixedType(result.table.primitive("usize"))) == error) return error;
                    const auto value = record(file, *item.repeat).constantBits;
                    if (!value && validatingDefault() && pendingConstant(file, *item.repeat)) return deferred;
                    if (!value) return fail(item.at.source, "type.repeat-count", "A repetition count must be compile-time known.");
                    if (!*value) return fail(item.at.source, "type.repeat-count", "A repetition count must be positive.");
                    count = *value;
                }
                if (count > UINT64_MAX - explicitCount) return fail(item.at.source, "type.repeat-count", "The element count does not fit in `usize`.");
                counts.push_back(count);
                explicitCount += count;
            }
            std::uint64_t position = 0;
            bool expanded = false, bad = false;
            bool known = !members || (members->completeBody && members->destructors.empty());
            std::vector<ID> fields(members ? members->fields.size() : 0, deferred);
            ConstantElements elements;
            ID spreadValue = deferred;
            for (std::size_t i = 0; i < initializers.size(); ++i) {
                const auto& [item, frame] = initializers[i];
                if (item.spread && item.value) {
                    const auto source = expression(file, *item.value, context);
                    bad |= source == error;
                    spreadValue = knownValue(file, *item.value, expected);
                    known &= spreadValue != deferred;
                    if (!init.named) {
                        if (expanded) return fail(item.at.source, "type.positional-expansion", "Only one expansion can fill a positional initializer.");
                        if (!capacity) capacity = result.table[source].length;
                        if (capacity) {
                            if (*capacity < explicitCount) return fail(item.at.source, "type.initializer-count", "The explicit elements exceed the available positions.");
                            const auto end = position + *capacity - explicitCount;
                            if (!members && spreadValue != deferred) {
                                std::uint64_t start = 0;
                                for (auto [limit, part] : result.table[spreadValue].elements.runs) {
                                    const auto first = std::max(start, position), last = std::min(limit, end);
                                    if (first < last) elements.append(part, last - first);
                                    start = limit;
                                }
                            }
                            position = end;
                        }
                    }
                    expanded = true;
                    continue;
                }
                const auto count = counts[i];
                ID element = members ? deferred : shape.parts.front();
                ID pattern = members ? deferred : elementPattern(context.pattern);
                std::size_t firstField = static_cast<std::size_t>(position);
                if (members) {
                    const SpelledName* field = item.field ? &*item.field : nullptr;
                    if (!field && init.named && item.value) {
                        const auto* name = std::get_if<NameExpr>(&ast(file).exprs[item.value->index].syntax);
                        if (name && name->name) field = &*name->name;
                    }
                    if (!init.named && (position >= members->fields.size() || count > members->fields.size() - position))
                        return fail(item.at.source, "type.initializer-count", "Too many positional field initializers.");
                    for (std::uint64_t n = 0; n < count; ++n) {
                        DeclarationRef ref{};
                        if (!init.named) ref = members->fields[static_cast<std::size_t>(position + n)];
                        else {
                            if (!field) return error;
                            const auto found = members->names.find(field->symbol);
                            if (found == members->names.end() || found->second.kind != "field")
                                return fail(field->at.source, "type.initializer-field", "This type has no field with that name.");
                            ref = *identityOf(found->second);
                            firstField = std::ranges::find_if(members->fields, [&](const auto& f) { return f == ref; }) - members->fields.begin();
                        }
                        const auto& binding = fieldBinding(ref);
                        if (!binding.name) continue;
                        if (!memberVisible(*members, binding.name->symbol, at))
                            return fail(item.at.source, "type.private-field", "This field is private here.");
                        if (!supplied.emplace(ref.file, binding.name->at.source.begin).second)
                            return fail(item.at.source, "type.duplicate-field", "This field already has an initializer.");
                        const auto fieldType = specializeType(expected, declarationType(ref));
                        if (n && fieldType != element) return fail(item.at.source, "type.repeat-type", "Repeated fields must have the same type.");
                        element = fieldType;
                        pattern = specializeType(context.pattern, declarationType(ref));
                        if (item.useDefault && !binding.initializer && !index.cImports.translatedFiles.contains(ref.file))
                            return fail(item.at.source, "type.field-default", "This field has no default value.");
                    }
                }
                if (item.value && inExpansion(frame, [&] { return expression(file, *item.value, {element, pattern}); }) == error) bad = true;
                ID shorthandValue = deferred;
                if (!item.value && item.field && !item.useDefault) {
                    const auto offset = item.field->at.source.begin;
                    const auto& resolvedNames = names.at(file);
                    const auto use = resolvedNames.shorthandFields.find(offset);
                    if (use != resolvedNames.shorthandFields.end()) {
                        const auto& entry = resolvedNames.uses[use->second];
                        const auto actual = result.table.valueType(resolved(&entry, false, element));
                        const auto target = result.table.valueType(element);
                        if (actual == error) bad = true;
                        else if (!result.table.accepts(target, actual, false)) {
                            mismatch(entry.range, target, actual);
                            bad = true;
                        } else {
                            record(file, id).shorthands.emplace_back(offset, TypedShorthand{use->second, actual, implicitConversions(actual, target)});
                            if (known && !bad) shorthandValue = convertConstant(bindingValue(entry), target);
                        }
                    }
                }
                if (known && !bad && !item.useDefault) {
                    const auto value = item.value ? inExpansion(frame, [&] { return knownValue(file, *item.value, element); }) : shorthandValue;
                    known = value != deferred;
                    if (known && members) std::fill_n(fields.begin() + firstField, count, value);
                    else if (known) elements.append(value, count);
                }
                position += count;
            }
            if (!members) {
                if (shape.length && position != *shape.length) return fail(closing(at), "type.initializer-count", "The initializer must fill every array element.");
                if (bad) return error;
                const auto array = result.table.wrap(TypeForm::Array, shape.parts.front(), position);
                if (known && elements.size() == position) {
                    SemanticType value{TypeForm::ValueArgument, {}, {array}};
                    value.elements = std::move(elements);
                    record(file, id).constantValue = result.table.intern(std::move(value));
                }
                return array;
            }
            for (auto ref : members->fields) {
                const auto& binding = fieldBinding(ref);
                if (!binding.name || supplied.contains({ref.file, binding.name->at.source.begin}) || result.table[specializeType(expected, declarationType(ref))].name == "void") continue;
                if (expanded && !memberVisible(*members, binding.name->symbol, at))
                    return fail(at, "type.private-field", "Expanding this value would read a private field.");
                if (!expanded && !binding.initializer && !index.cImports.translatedFiles.contains(ref.file))
                    return fail(initializerSite(at, init), "type.missing-field", "The required field " + diagnosticCode(interner.text(binding.name->symbol)) + " has no initializer.");
            }
            if (known && !bad) {
                for (std::size_t i = 0; i < fields.size(); ++i) {
                    const auto ref = members->fields[i];
                    const auto& field = fieldBinding(ref);
                    if (fields[i] == deferred && spreadValue != deferred && field.name && !supplied.contains({ref.file, field.name->at.source.begin}))
                        fields[i] = result.table[spreadValue].elements.at(i);
                    if (fields[i] == deferred) fields[i] = fieldDefault(ref, expected, specializeType(expected, declarationType(ref)));
                    if (fields[i] == error) return error;
                    if (fields[i] == deferred) return expected;
                    elements.append(fields[i]);
                }
                SemanticType value{TypeForm::ValueArgument, {}, {expected}};
                value.elements = std::move(elements);
                record(file, id).constantValue = result.table.intern(std::move(value));
            }
            return bad ? error : expected;
        }

        inline ID equalityType(ID value, std::set<ID>& visiting, bool builtinOnly = false) {
            const auto boolean = result.table.primitive("bool");
            value = result.table.valueType(value);
            const auto& shape = result.table[value];
            if (
                TypeTable::width(shape.name)
                || shape.name == "bool"
                || shape.form == TypeForm::Pointer
                || shape.form == TypeForm::Nullable
                || comparableCallable(shape)
            ) return boolean;
            if (shape.form == TypeForm::Array) {
                const auto& element = result.table[shape.parts.front()];
                return TypeTable::width(element.name) || element.name == "bool" ? boolean : error;
            }
            if (value == deferred || shape.form == TypeForm::Parameter) return deferred;
            if (!builtinOnly && (ownOperator(value, "==", 2, 0) || mayHaveTraitMembers(value))) return deferred;
            const auto* members = membersOf(value);
            if (!members || !members->enumeration || result.table[enumTag(*members)].name == "void") return error;
            for (auto parent : visiting)
                if (result.table[parent].declaration == shape.declaration && !hasTypeArgument(parent, value)) return deferred;
            visiting.insert(value);
            ID answer = boolean;
            for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                const auto ref = *identityOf(target);
                if (const auto payload = variantItem(ref).payload) {
                    const auto supports = equalityType(specializeType(value, type(ref.file, *payload)), visiting);
                    if (supports != boolean) answer = supports;
                    if (answer == error) break;
                }
            }
            visiting.erase(value);
            return answer;
        }

        inline std::optional<ID> builtinComparison(FileID file, ExprID id, const ExprID* left, ID a,
            const ExprID* right, ID b, std::string_view op) {
            if (a == deferred || b == deferred) return {};
            const auto boolean = result.table.primitive("bool");
            const bool equality = op == "==" || op == "!=";
            const auto& x = result.table[a];
            const auto& y = result.table[b];
            if (x.name == "^" || y.name == "^") return result.table.primitive("^");
            if (TypeTable::width(x.name) && TypeTable::width(y.name)) {
                if (result.table.accepts(a, b, false)) {
                    finish(file, *right, b, a, false);
                    foldComparison(file, id, *left, *right, a, op);
                    return boolean;
                }
                if (result.table.accepts(b, a, false)) {
                    finish(file, *left, a, b, false);
                    foldComparison(file, id, *left, *right, b, op);
                    return boolean;
                }
            }
            if (
                equality
                && x.form == TypeForm::Array
                && y.form == TypeForm::Array
                && x.parts == y.parts
                && result.table[x.parts.front()].form == TypeForm::Primitive
            ) {
                const auto l = record(file, *left).constantValue, r = record(file, *right).constantValue;
                if (l && r) {
                    const auto& one = result.table[*l].elements;
                    const auto& two = result.table[*r].elements;
                    bool same = one.size() == two.size();
                    const auto& element = result.table[x.parts.front()].name;
                    for (std::size_t i = 0, j = 0; same && i < one.runs.size(); ) {
                        const auto [endA, partA] = one.runs[i];
                        const auto [endB, partB] = two.runs[j];
                        const auto aBits = *result.table[partA].bits, bBits = *result.table[partB].bits;
                        if (element == "f32") same = std::bit_cast<float>(static_cast<std::uint32_t>(aBits)) == std::bit_cast<float>(static_cast<std::uint32_t>(bBits));
                        else if (element == "f64") same = std::bit_cast<double>(aBits) == std::bit_cast<double>(bBits);
                        else same = aBits == bBits;
                        if (endA <= endB) ++i;
                        if (endB <= endA) ++j;
                    }
                    record(file, id).constantBits = same == (op == "==");
                }
                return boolean;
            }
            if (equality && a == b) {
                if (x.name == "bool") {
                    foldComparison(file, id, *left, *right, a, op);
                    return boolean;
                }
                if (comparableCallable(x)) return boolean;
                if (const auto* members = membersOf(a); members && members->enumeration) {
                    if (enumTag(*members) != result.table.primitive("void")) {
                        std::set<ID> visiting;
                        if (equalityType(a, visiting, true) == boolean) return boolean;
                    }
                }
            }
            if (equality && (x.form == TypeForm::Pointer || x.form == TypeForm::Nullable || y.form == TypeForm::Pointer || y.form == TypeForm::Nullable)) {
                if (result.table.accepts(a, b, false)) { finish(file, *right, b, a, false); return boolean; }
                if (result.table.accepts(b, a, false)) { finish(file, *left, a, b, false); return boolean; }
            }
            return {};
        }

        // Speculative expression checks can evaluate defaults, constraints and
        // declaration conditions. Keep diagnostics and instances local to the trial.
        template <typename Apply>
        inline auto checkingTrial(Apply apply) -> decltype(apply(std::declval<TypeChecker&>())) {
            TypeChecker trial = *this;
            trial.result.diagnostics.clear();
            std::deque<FunctionInstance> frames;
            std::deque<Scope> scopes;
            std::map<FunctionInstance*, FunctionInstance*> remapped;
            const auto copyFrame = [&](FunctionInstance* original, std::size_t instance) -> FunctionInstance* {
                if (!original) return nullptr;
                auto [found, fresh] = remapped.try_emplace(original);
                if (fresh)
                    found->second = instance < result.instances.size() && original == &result.instances[instance]
                        ? &trial.result.instances[instance] : &frames.emplace_back(*original);
                return found->second;
            };
            trial.current = copyFrame(current, currentID);
            for (auto& caller : trial.constantCallers) {
                caller.instance = copyFrame(caller.instance, caller.id);
                caller.bindings = &scopes.emplace_back(*caller.bindings);
            }
            trial.expansionOwner = copyFrame(expansionOwner, result.instances.size());
            std::optional<DefaultEvaluation> evaluating;
            if (evaluatingDefault) trial.evaluatingDefault = &evaluating.emplace(*evaluatingDefault);
            return apply(trial);
        }

        inline std::optional<ID> comparisonOperator(FileID file, ExprID id, std::string_view op, ExprID left, std::optional<ID> a,
            ExprID right, std::optional<ID> b, bool equalityPart) {
            const auto at = ast(file).exprs[id.index].source;
            const auto reversed = op == "<" ? ">" : op == ">" ? "<" : "==";
            struct Choice {
                OperatorMatch match;
                ID owner;
                ID actual;
                ExprID self;
                ExprID operand;
                bool right;
            };
            const auto tryMatch = [&](TypeChecker& checker, Choice& choice, ComparisonProbe* probe) {
                auto& [match, owner, actual, self, operand, onRight] = choice;
                if (owner == deferred) {
                    owner = checker.expression(file, self);
                    if (owner.index <= inferred.index) return owner;
                    match = checker.lookupOperator(at, owner, onRight ? reversed : op, 2, 0, {}, deferred, false);
                    if (match.ambiguous)
                        return checker.fail(at, "type.ambiguous-operator", "More than one visible trait supplies this comparison on an operand.");
                    if (!match.ref) return deferred;
                }
                ArgumentFailure failure;
                const auto signature = checker.selectOperator(file, id, match, owner, 0, operand, actual, &failure, nullptr, deferred, probe);
                if (failure.parameter) return checker.argumentFailure(at, failure);
                if (signature.index <= inferred.index) return signature;
                const auto& parts = checker.result.table[signature].parts;
                if (parts.size() != 3 || !checker.result.table.accepts(parts[2], actual, true)) return deferred;
                if (!checker.operatorDecl(*match.ref).comptimeParameters)
                    return actual == deferred
                        ? checker.expression(file, operand, fixedType(parts[2]), true)
                        : actual;
                return checker.record(file, operand).type;
            };

            std::vector<Choice> candidates;
            for (const bool onRight : {false, true}) {
                const auto owner = onRight ? b : a;
                const auto self = onRight ? right : left;
                const auto other = onRight ? a : b;
                const auto actual = other.value_or(deferred);
                const auto operand = onRight ? left : right;
                OperatorMatch match{};
                if (owner) {
                    match = lookupOperator(at, *owner, onRight ? reversed : op, 2, 0, {}, deferred, false);
                    if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this comparison on an operand.");
                    if (!match.ref) continue;
                }
                else if (argumentKind(file, self) == ArgumentKind::Contextual) continue;
                // The same declaration, receiver and argument types deduce
                // the same compile-time arguments.
                if (match.ref && !candidates.empty() && candidates.front().match.ref == match.ref && candidates.front().owner == owner
                    && actual != deferred && candidates.front().actual == actual) continue;
                candidates.push_back({match, owner.value_or(deferred), actual, self, operand, onRight});
            }
            if (candidates.empty()) return {};

            const auto apply = [&](Choice& candidate) -> std::optional<ID> {
                const auto prior = record(file, candidate.operand);
                const auto actual = tryMatch(*this, candidate, nullptr);
                if (candidate.actual != deferred) record(file, candidate.operand) = prior;
                if (actual == error) return error;
                if (actual.index <= inferred.index) return {};
                auto& checked = record(file, id);
                if (equalityPart) {
                    checked.equalityOperator = candidate.match.ref;
                    checked.equalityInstance = candidate.match.instance;
                    checked.equalityReversed = candidate.right;
                }
                else {
                    checked.target = candidate.match.ref;
                    checked.instance = candidate.match.instance;
                    checked.comparisonReversed = candidate.right;
                }
                return result.table.primitive("bool");
            };
            // With no competing candidate there is no other deduction to
            // protect. Preserve the ordinary call diagnostics on this path.
            if (candidates.size() == 1 && candidates.front().match.ref) return apply(candidates.front());

            Choice* selected = nullptr;
            std::optional<DeclarationRef> selectedSource;
            std::string selectedOwner;
            std::vector<Diagnostic> rejected;
            for (auto& candidate : candidates) {
                const auto& [match, owner, actual, self, operand, onRight] = candidate;
                auto source = match.ref;
                auto ownerName = result.table.spelling(owner);
                const auto sig = match.ref && !match.trait && !operatorDecl(*match.ref).comptimeParameters
                    && !operatorDecl(*match.ref).condition ? knownOperatorSignature(*match.ref, owner) : deferred;
                bool applies = false;
                if (sig.index > inferred.index && actual != deferred) {
                    applies = result.table.accepts(result.table[sig].parts[2], actual, true);
                }
                else {
                    ComparisonProbe probe;
                    auto [matched, target, targetOwner, ambiguous, issues] = checkingTrial([&](TypeChecker& trial) {
                        auto attempt = candidate;
                        const auto result = tryMatch(trial, attempt, &probe);
                        return std::tuple{result.index > inferred.index, attempt.match.ref, trial.result.table.spelling(attempt.owner),
                            attempt.match.ambiguous, std::move(trial.result.diagnostics)};
                    });
                    if (probe.invalidCondition || ambiguous) {
                        for (auto& diagnostic : issues) fail(std::move(diagnostic));
                        return error;
                    }
                    applies = matched && std::ranges::none_of(issues, [](const auto& diagnostic) {
                        return diagnostic.severity == DiagnosticSeverity::Error;
                    });
                    source = target;
                    ownerName = std::move(targetOwner);
                    if (!applies && target && rejected.empty()) rejected = std::move(issues);
                }
                if (!applies) continue;
                if (selected)
                    return fail(at, "type.ambiguous-operator", "Both operands supply an applicable comparison operator.", {}, {
                        {operatorDecl(*selectedSource).operation.at.source, "Candidate on " + selectedOwner, true},
                        {operatorDecl(*source).operation.at.source, "Candidate on " + ownerName, true}
                    });
                selected = &candidate;
                selectedSource = source;
                selectedOwner = std::move(ownerName);
            }
            if (!selected) {
                if (rejected.empty()) return {};
                for (auto& diagnostic : rejected) fail(std::move(diagnostic));
                return error;
            }
            return apply(*selected);
        }

        inline ID comparison(FileID file, ExprID id, const ComparisonExpr& test) {
            const auto boolean = result.table.primitive("bool");
            auto& checked = record(file, id);
            checked.target.reset();
            checked.instance.reset();
            checked.equalityOperator.reset();
            checked.equalityInstance.reset();
            checked.equalityConversion.reset();
            checked.comparisonReversed = false;
            checked.equalityReversed = false;
            checked.builtin = {};
            const auto* left = std::get_if<ExprID>(&test.left);
            const auto* right = std::get_if<ExprID>(&test.right);
            const auto typeComparison = [&] {
                const auto a = aliasOperand(file, test.left), b = aliasOperand(file, test.right);
                checked.builtin = "type-comparison";
                if (a == error || b == error) return error;
                if ((concreteType(a) || genericDeclaration(a)) && (concreteType(b) || genericDeclaration(b)))
                    checked.constantBits = (a == b) == (interner.text(test.operation) == "==");
                return boolean;
            };
            if (!left || !right) return typeComparison();
            if (namesType(file, *left) || namesType(file, *right)) return typeComparison();
            const auto op = interner.text(test.operation);
            auto constants = literals(file);
            if (constants.matches(*left) && constants.matches(*right)) return constants.compare(id, *left, *right, op);
            const auto at = ast(file).exprs[id.index].source;
            const OperatorOperandScope reuse{*this, at};
            const auto a = probeOperand(file, *left);
            const auto b = probeOperand(file, *right);
            if (a == error || b == error) return error;
            const auto traitObject = [&](std::optional<ID> type) {
                return type && result.table[*type].form == TypeForm::TraitImplementation;
            };
            if (traitObject(a) || traitObject(b))
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an operator operand.");
            const auto leftKind = argumentKind(file, *left), rightKind = argumentKind(file, *right);
            const bool simpleLeft = leftKind == ArgumentKind::Contextual, simpleRight = rightKind == ArgumentKind::Contextual;
            const auto needsType = [&](ExprID operand) { return requiresOperandType(file, operand) || constants.matches(operand); };
            const auto natural = [&](TypeChecker& checker, bool fallback) {
                const auto independently = [&](ExprID operand, std::optional<ID> type, bool simple) {
                    return type ? *type : simple ? deferred : checker.expression(file, operand);
                };
                auto x = independently(*left, a, simpleLeft), y = independently(*right, b, simpleRight);
                // The built-in contexts apply to the operand itself. They don't
                // propagate a type into the branches of if or match.
                const auto builtinContext = [&](ID other, ExprID operand) {
                    if (other.index <= inferred.index) return false;
                    const auto& type = checker.result.table[other];
                    auto numbers = checker.literals(file);
                    if (numbers.matches(operand)) return TypeTable::width(type.name) && numbers.fits(operand, other);
                    if (op != "==" && op != "!=") return false;
                    const auto& syntax = ast(file).exprs[ungroup(file, operand).index].syntax;
                    if (const auto* literal = std::get_if<LiteralExpr>(&syntax); literal && interner.text(literal->spelling) == "void")
                        return type.form == TypeForm::Nullable;
                    if (const auto* members = checker.membersOf(other))
                        return members->enumeration && checker.enumTag(*members) != checker.result.table.primitive("void");
                    return false;
                };
                if (x == error || y == error) return std::pair{x, y};
                if (!a && simpleLeft && (fallback || builtinContext(y, *left))) x = checker.expression(file, *left, fixedType(y));
                if (!b && simpleRight && (fallback || builtinContext(x, *right))) y = checker.expression(file, *right, fixedType(x));
                return std::pair{x, y};
            };
            const auto primary = op == "!=" ? std::string_view{"=="} : op == "<=" || op == ">=" ? op.substr(0, 1) : op;
            if (a && b) {
                if (auto builtin = builtinComparison(file, id, left, *a, right, *b, op)) return *builtin;
            }
            else if ((!a || builtinOperator(*a, primary, 2)) && (!b || builtinOperator(*b, primary, 2))) {
                const bool builtinApplies = checkingTrial([&](TypeChecker& trial) {
                    const auto [x, y] = natural(trial, false);
                    return x != error && y != error && trial.builtinComparison(file, id, left, x, right, y, op).has_value()
                        && std::ranges::none_of(trial.result.diagnostics,
                            [](const Diagnostic& diagnostic) { return diagnostic.severity == DiagnosticSeverity::Error; });
                });
                if (builtinApplies) {
                    const auto [x, y] = natural(*this, false);
                    if (auto builtin = builtinComparison(file, id, left, x, right, y, op)) return *builtin;
                }
            }

            if (auto value = comparisonOperator(file, id, primary, *left, a, *right, b, false)) {
                if (*value == error || primary == op || op == "!=") return *value;
                const auto x = record(file, *left).type, y = record(file, *right).type;
                std::set<ID> visiting;
                if (x == y && equalityType(x, visiting, true) == boolean) {
                    record(file, id).builtin = "inclusive-comparison";
                    return boolean;
                }
                // Test built-in equality on the types selected by the strict
                // comparison. Any conversions belong only to the equality arm.
                if (auto conversion = x != y && builtinOperator(x, "==", 2) && builtinOperator(y, "==", 2)
                        ? checkingTrial([&](TypeChecker& trial) -> std::optional<ComparisonConversion> {
                    auto& l = trial.record(file, *left).conversions;
                    auto& r = trial.record(file, *right).conversions;
                    l.clear();
                    r.clear();
                    if (!trial.builtinComparison(file, id, left, x, right, y, "==")) return {};
                    if (!l.empty()) return ComparisonConversion{false, std::move(l)};
                    return ComparisonConversion{true, std::move(r)};
                }) : std::nullopt) {
                    auto& typed = record(file, id);
                    typed.builtin = "inclusive-comparison";
                    if (!conversion->steps.empty()) typed.equalityConversion = std::move(conversion);
                    return boolean;
                }
                if (auto equal = comparisonOperator(file, id, "==", *left, x, *right, y, true)) return *equal;
                return fail(at, "type.comparison", "An inclusive comparison also requires equality for these operands.");
            }
            const auto pending = [&](std::optional<ID> value) {
                return value && (*value == deferred || result.table[*value].form == TypeForm::Parameter);
            };
            if (pending(a) || pending(b)) return deferred;
            const auto unsupported = [&] { return fail(at, "type.comparison", "These operands do not support this comparison."); };
            if (!a && !b && simpleLeft && simpleRight && needsType(*left) && needsType(*right))
                return unsupported();
            const auto [x, y] = natural(*this, true);
            if (x == error || y == error) return error;
            if (auto builtin = builtinComparison(file, id, left, x, right, y, op)) return *builtin;
            if (x == deferred || y == deferred || result.table[x].form == TypeForm::Parameter || result.table[y].form == TypeForm::Parameter)
                return deferred;
            if ((op == "==" || op == "!=") && x == y) {
                if (const auto* members = membersOf(x); members && members->enumeration) {
                    if (enumTag(*members) == result.table.primitive("void"))
                        return fail(at, "type.untagged-equality", "An untagged enum has no equality operator.");
                    std::set<ID> visiting;
                    const auto supports = equalityType(x, visiting, true);
                    return supports == error ? fail(at, "type.comparison", "Each enum payload must support equality.") : supports;
                }
            }
            return unsupported();
        }

        inline ID iteratorStep(SourceRange at, ID yielded, ID returned) {
            const auto* module = &index.graph.modules.front();
            for (auto name : {"std", "iterator"}) {
                const auto symbol = interner.find(name);
                if (!symbol) { module = nullptr; break; }
                const auto child = module->children.find(*symbol);
                if (child == module->children.end()) { module = nullptr; break; }
                module = &index.graph.modules[child->second.index];
            }
            const auto name = interner.find("Step");
            if (!module || !name)
                return fail(at, "type.iterator-step-missing", "Resuming this iterator requires std:iterator:Step.");
            const auto binding = module->lookupPathStep(*name, false, true);
            const auto* item = std::get_if<ModuleBinding>(&binding);
            const auto* ref = item ? std::get_if<DeclarationRef>(item) : nullptr;
            if (!ref)
                return fail(at, "type.iterator-step-missing", "Resuming this iterator requires std:iterator:Step.");
            const auto malformed = [&] {
                return fail(at, "type.iterator-step-shape", "std:iterator:Step must declare type parameters and the variants Yielded(Y) and Returned(R), in that order, with Returned as a failure variant.");
            };
            const auto* decl = std::get_if<EnumDecl>(&syntaxOf(*ref));
            if (!decl || !decl->name || !decl->parameters || decl->parameters->items.size() != 2 || decl->condition) return malformed();
            const auto& params = *decl->parameters;
            for (const auto& param : params.items)
                if (!param.category || interner.text(*param.category) != "type" || param.pack || param.constraint) return malformed();
            const auto* members = membersOf(nominal(*ref, *decl->name));
            if (!members || !members->completeBody || enumTag(*members) == result.table.primitive("void")) return malformed();
            const Site key{ref->file, ref->declaration.index};
            collectParameters(key, params, typeParameters);
            const auto generic = typeParameters.find(key);
            if (generic == typeParameters.end() || generic->second.parameters.size() != 2) return malformed();
            const auto& variants = decl->body.variants;
            if (variants.size() != 3 || !std::holds_alternative<FailureSection>(variants[1])) return malformed();
            for (std::size_t i = 0; i < 2; ++i) {
                const auto* variant = std::get_if<Variant>(&variants[i * 2]);
                if (!variant || !variant->name || !variant->payload
                    || interner.text(variant->name->symbol) != (i == 0 ? "Yielded" : "Returned")
                    || type(ref->file, *variant->payload) != generic->second.parameters[i]) return malformed();
            }
            auto shape = result.table[nominal(*ref, *decl->name)];
            shape.parts = {yielded, returned};
            const auto id = internType(std::move(shape), at);
            instantiationSites.try_emplace(id, at);
            return permittedType(id, at) ? id : error;
        }

        inline ID iterationSignature(FileID file, ExprID operand, OperatorMatch& match, ID owner) {
            const auto& op = operatorDecl(*match.ref);
            if (!checkingDefinitions || concreteType(owner) || result.table[owner].form == TypeForm::TraitSelf)
                return selectOperator(file, operand, match, owner, 0);
            if (match.trait || op.condition || op.comptimeParameters || !op.result) return deferred;
            return specializeType(owner, memberSignature(*match.ref, *op.result, op.parameters, owner));
        }

        inline ID iteratorType(FileID file, ExprID operand, ID source, bool mutableItem, ID expected = deferred) {
            const auto& shape = result.table[source];
            if (shape.form == TypeForm::Iterator || source == error || source == deferred || shape.name == "^") return source;
            const auto at = ast(file).exprs[operand.index].source;
            if (shape.form == TypeForm::TraitImplementation)
                return fail(at, "type.operator-operand", "A trait implementation object cannot be an iteration operand.");
            const auto* post = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, operand).index].syntax);
            const bool grant = post && interner.text(post->operation) == "!";
            const bool mutableTemporary = mutableItem && category(file, operand) == ValueCategory::Prvalue;
            if (shape.form == TypeForm::Slice && grant)
                return fail(at, "type.iterable", "A slice has no mutable iteration operator.");
            if (shape.form != TypeForm::Range && shape.form != TypeForm::InclusiveRange && shape.form != TypeForm::Array && shape.form != TypeForm::Slice) {
                auto match = lookupOperator(at, source, grant || mutableTemporary ? "in!" : "in", 1, 0);
                if (mutableTemporary && !grant && !match.ambiguous) {
                    const auto fits = match.ref && (expected.index <= inferred.index || checkingTrial([&](TypeChecker& trial) {
                        auto candidate = match;
                        const auto signature = trial.iterationSignature(file, operand, candidate, source);
                        const auto& sig = trial.result.table[signature];
                        return !sig.parts.empty() && trial.result.table.accepts(expected, sig.parts.front(), false);
                    }));
                    if (!fits) match = lookupOperator(at, source, "in", 1, 0);
                }
                if (match.ambiguous) return fail(at, "type.ambiguous-operator", "More than one visible trait supplies this iteration operator.");
                if (match.ref && operatorDecl(*match.ref).result) {
                    const auto signature = iterationSignature(file, operand, match, source);
                    auto& checked = record(file, operand);
                    checked.iterationOperator = match.ref;
                    checked.iterationInstance = match.instance;
                    if (signature.index <= inferred.index) return signature;
                    return result.table[signature].parts.front();
                }
                if (shape.form == TypeForm::Parameter) return deferred;
                if (const auto* members = membersOf(source); members && !members->completeBody) return deferred;
                return fail(at, "type.iterable", grant ? "This value does not provide a mutable iteration operator." : "This value does not provide an iteration operator.");
            }
            auto element = shape.parts.front();
            if (shape.form != TypeForm::Slice && (grant || mutableTemporary))
                element = result.table.wrap(TypeForm::Mutable, element);
            const auto pointer = result.table.wrap(TypeForm::Pointer, element);
            return result.table.intern({TypeForm::Iterator, {}, {pointer, result.table.primitive("void")}});
        }

        inline void loopBinding(FileID file, StmtID id, const IteratorFor& head, ID source, ID iter, ID binding, bool mut) {
            auto& checked = statementRecord(file, id);
            checked.iterator = iter;
            const bool view = result.table[source].form != TypeForm::Iterator;
            checked.iterationView = view;
            if (!head.name) return;
            if (iter == error || iter == deferred || result.table[iter].name == "^") {
                bind(head.name, fixedType(iter == error ? error : deferred));
                return;
            }
            const auto element = iterationElement(iter, view);
            const auto actual = result.table.valueType(element);
            const auto want = result.table.valueType(binding);
            auto pattern = expressionPattern(file, head.iterable);
            if (const auto op = record(file, head.iterable).iterationOperator) {
                if (const auto& returns = operatorDecl(*op).result) pattern = specializeType(pattern, type(op->file, *returns));
            }
            if (view && result.table[pattern].form != TypeForm::Iterator) {
                if (result.table[pattern].form == TypeForm::Range || result.table[pattern].form == TypeForm::InclusiveRange
                    || result.table[pattern].form == TypeForm::Array || result.table[pattern].form == TypeForm::Slice)
                    pattern = result.table[pattern].parts.front();
                else pattern = actual;
            } else if (result.table[pattern].form == TypeForm::Iterator) {
                pattern = iterationElement(pattern, view);
            } else pattern = actual;
            pattern = result.table.valueType(pattern);
            const auto badBinding = [&](std::string_view code, std::string_view message) {
                fail(head.at.source, std::string(code), std::string(message));
                bind(head.name, fixedType(error));
            };
            if (element == error) {
                bind(head.name, fixedType(error));
                return;
            }
            if (head.type && result.table[want].name == "void"
                && !dependsOnParameter(ast(file).types[head.type->index].source)) {
                badBinding("type.iteration-type", "A loop binding cannot be declared with the type void.");
                return;
            }
            if (result.table[actual].name == "void" && result.table[pattern].name == "void") {
                badBinding("type.iteration-type", "This iterator produces no value to bind. Use for void in iterable.");
                return;
            }
            if (view && mut && result.table[element].form != TypeForm::Mutable) {
                badBinding("own.loop-grant", "The iterable must grant access to mutable elements.");
                return;
            }
            if (!result.table.accepts(want, actual, view)) {
                badBinding("type.iteration-type", view ? "The loop binding must match the element type."
                    : "The yielded value does not convert to the declared loop binding type.");
                return;
            }
            const bool inferredBinding = want == inferred || want == deferred;
            if (!inferredBinding) {
                checked.itemConversions = implicitConversions(actual, want);
                pattern = writtenPattern(file, *head.type, binding);
            }
            bind(head.name, bindingType({inferredBinding ? actual : want, pattern}, mut));
        }

        inline ID inferName(FileID file, ExprID id, Expected targetType, ExpressionUse context) {
            const auto& node = ast(file).exprs[id.index];
            const auto& syntax = node.syntax;
            const auto expected = targetType.type;
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.operation) {
                if (path->segment.operation->conversion)
                    return fail(path->segment.operation->at.source, "type.conversion-path", "A conversion operator cannot be named in a path.", "Use `as` to call a conversion operator.");
                return functionValue(file, id, operatorValue(file, id, *path, expected), context);
            }
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                const auto item = interner.text(path->segment.name->symbol);
                const auto* name = use(file, id);
                if (name && name->target.kind == "type-dependent" && (item == "inf" || item == "nan" || item == "fromBits" || item == "toBits")) {
                    const auto owner = pathOwner(file, id, *path);
                    if (floatingType(owner)) {
                        if (path->segment.arguments) return fail(node.source, "type.argument-count", "This member takes no compile-time arguments.");
                        auto& checked = record(file, id);
                        checked.builtin = item;
                        if (item == "inf" || item == "nan") {
                            const bool single = result.table[owner].name == "f32";
                            checked.constantBits = item == "inf" ? (single ? 0x7f800000ull : 0x7ff0000000000000ull)
                                : (single ? 0x7fc00000ull : 0x7ff8000000000000ull);
                            return owner;
                        }
                        const auto bits = floatBitsType(owner);
                        const bool fromBits = item == "fromBits";
                        const auto signature = callableType({TypeForm::Closure, {}, fromBits ? std::vector<ID>{owner, bits} : std::vector<ID>{bits, owner}, {false}});
                        if (context != ExpressionUse::Callee) {
                            using Builtin = ConstantFunction::Builtin;
                            const bool single = result.table[owner].name == "f32";
                            const auto builtin = fromBits ? (single ? Builtin::F32FromBits : Builtin::F64FromBits)
                                : (single ? Builtin::F32ToBits : Builtin::F64ToBits);
                            SemanticType value{TypeForm::ValueArgument, {}, {signature}};
                            value.function = ConstantFunction{{}, {}, false, {}, builtin};
                            checked.constantValue = result.table.intern(std::move(value));
                        }
                        return signature;
                    }
                }
                const auto* pack = operandName(file, path->base);
                if (pack && pack->target.kind == "reflection-pack" && pack->expansion) {
                    const auto selected = selectedPackElement(*pack);
                    if (!selected) return deferred;
                    const auto* fields = expandedFieldPack(file, *pack);
                    if (!fields || *selected >= fields->fields.size()) return deferred;
                    const auto field = fields->fields[*selected];
                    if (item == "name") {
                        const auto& declaration = std::get<FieldDecl>(syntaxOf(field));
                        const auto& name = declaration.fields[field.declarator].name;
                        if (!name) return deferred;
                        const auto spelling = "\"" + std::string(interner.text(name->symbol)) + "\"";
                        return LiteralTyper{result.table, result.diagnostics, node.source, record(file, id)}
                            .quoted(spelling, false, expected);
                    }
                    if (item == "index") {
                        record(file, id).constantBits = *selected;
                        return result.table.primitive("usize");
                    }
                    return fail(path->segment.name->at.source, "type.field-reflection", "This field reflection item is unavailable.");
                }
                if (item == "index") {
                    const auto field = std::visit([&](auto id) { return use(file, id); }, path->base);
                    if (field && field->target.kind == "field") if (const auto* ref = identity(field)) {
                        const auto it = owners.find({ref->file, ref->declaration.index});
                        if (it != owners.end()) {
                            const auto& fields = index.members.at(it->second).fields;
                            auto pos = std::ranges::find_if(fields, [&](auto field) { return field == *ref; });
                            if (pos != fields.end()) {
                                record(file, id).constantBits = pos - fields.begin();
                                return result.table.primitive("usize");
                            }
                        }
                    }
                }
                if (item == "len") if (auto ns = reflectionBase(file, path->base, "fields")) {
                    if (auto subject = reflectionBase(file, *ns)) {
                        if (const auto* members = membersOf(reflectionType(file, *subject))) {
                            record(file, id).constantBits = members->fields.size();
                            return result.table.primitive("usize");
                        }
                    }
                }
                if (item == "size" || item == "align" || item == "is_array" || item == "is_compound" || item == "len") {
                    if (const auto base = reflectionBase(file, path->base)) {
                        const auto subject = reflectionType(file, *base);
                        if (subject == error || valueTypeAt(subject, node.source) == error) return error;
                        if (!concreteType(subject)) return deferred;
                        const auto& shape = result.table[subject];
                        if (item == "is_compound") {
                            const auto* m = membersOf(subject);
                            record(file, id).constantBits = m && !m->enumeration;
                            return result.table.primitive("bool");
                        }
                        if (item == "is_array") {
                            record(file, id).constantBits = shape.form == TypeForm::Array;
                            return result.table.primitive("bool");
                        }
                        if (item == "len") {
                            if (shape.form != TypeForm::Array) return fail(node.source, "type.array-reflection", "`len` requires an array type.");
                            record(file, id).constantBits = shape.length;
                            return result.table.primitive("usize");
                        }
                        TargetLayouts layouts(result.table, [&](ID id) { return layoutMembers(id); });
                        try {
                            const auto& layout = layouts.get(subject);
                            record(file, id).constantBits = item == "size" ? layout.size : layout.alignment;
                        } catch (const std::runtime_error&) {
                            record(file, id).layoutType = subject;
                            record(file, id).builtin = item;
                        }
                        return result.table.primitive("usize");
                    }
                }
            }
            if (auto query = dupQuery(file, id)) {
                const auto target = aliasOperand(file, query->first);
                if (genericDeclaration(target))
                    return fail(node.source, "own.dup-type", "Use a concrete instantiation for this `dup` query.");
                if (target == deferred) {
                    if (const auto* e = std::get_if<ExprID>(&query->first)) {
                        const auto* ref = identity(use(file, *e));
                        if (ref && typeParameters.contains({ref->file, ref->declaration.index}) && !typeArguments(file, *e))
                            return fail(node.source, "own.dup-type", "Use a concrete instantiation for this `dup` query.");
                    }
                    return deferred;
                }
                if (target == error) return error;
                record(file, id).constantBits = duplication(target) == (query->second ? DupMode::Implicit : DupMode::Disabled);
                return result.table.primitive("bool");
            }
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                const auto* entry = use(file, id);
                if (entry && entry->target.kind == "field") return fieldPathError(entry->range, path->segment);
                const auto* ref = identity(entry);
                const auto owner = ref ? owners.find({ref->file, ref->declaration.index}) : owners.end();
                if (
                    entry
                    && (
                        entry->target.kind == "type-dependent"
                        || (owner != owners.end() && typeParameters.contains(owner->second) && entry->target.kind == "method")
                    )
                ) {
                    if (auto constructed = variant(file, id, targetType)) return *constructed;
                    const auto member = dependentMember(file, id, *path);
                    if (member == deferred && context != ExpressionUse::Callee) {
                        const auto& checked = record(file, id);
                        const auto ref = checked.target;
                        if (checked.traitOwner && checked.trait && checked.traitDeclaration) {
                            const auto declaration = *checked.traitDeclaration;
                            const auto& fn = std::get<FunctionDecl>(syntaxOf(declaration));
                            auto pattern = methodPattern(declaration);
                            if (!pattern) return deferred;
                            pattern->signature = traitSignature(declaration, *checked.traitOwner, *checked.trait, pattern->parameters);
                            return functionValue(file, id, genericValue(file, id, declaration, fn,
                                comptimeParameters(fn), *pattern, expected), context);
                        }
                        const auto owner = pathOwner(file, id, *path);
                        if (ref && result.table[owner].form == TypeForm::Nominal && result.table[owner].declaration)
                            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(*ref)); fn && (fn->comptimeParameters || runtimePacks(fn->parameters)))
                                return functionValue(file, id, genericMember(file, id, nullptr, targetType, *ref, *fn,
                                    *result.table[owner].declaration, owner, DeductionMode::Final), context);
                    }
                    return functionValue(file, id, member, context);
                }
            }
            if (const auto ref = parametricConstant(use(file, id))) return constantInstance(file, id, *ref);
            if (context != ExpressionUse::Callee) if (const auto* ref = identity(use(file, id))) {
                const auto generic = generics.find({ref->file, ref->declaration.index});
                const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(*ref));
                if (fn && generic != generics.end()) {
                    if (const auto site = owners.find(generic->first); site != owners.end()) {
                        if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                            const auto owner = pathOwner(file, id, *path);
                            if (const auto* members = membersOf(owner); members && !memberVisible(*members, path->segment.name->symbol, node.source))
                                return fail(node.source, "type.private-field", "This member is private here.");
                            return functionValue(file, id, genericMember(file, id, nullptr, targetType, *ref, *fn,
                                site->second, owner, DeductionMode::Final), context);
                        }
                    }
                    else return functionValue(file, id, genericValue(file, id, *ref, *fn, comptimeParameters(*fn), generic->second, expected), context);
                }
            }
            if (const auto* args = typeArguments(file, id)) {
                const auto* name = use(file, id);
                if (name && name->target.status == NameStatus::None) return resolved(name, false, deferred);
                if (name && name->target.kind == "CKeywordType") return appliedType(file, name, *args);
                if (const auto* ref = identity(name))
                    if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(*ref)); fn && !fn->comptimeParameters)
                        return fail(args->at.source, "type.argument-count", "This function takes no compile-time arguments.");
                return deferred;
            }
            if (const auto* name = std::get_if<NameExpr>(&syntax); name && name->name) {
                auto word = interner.text(name->name->symbol);
                if (word == "true" || word == "false") record(file, id).constantBits = word == "true";
            }
            if (auto constructed = variant(file, id, targetType)) return *constructed;
            if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                if (const auto* base = std::get_if<ExprID>(&path->base)) {
                    const auto* name = std::get_if<NameExpr>(&ast(file).exprs[base->index].syntax);
                    if (name && name->compiler) return fail(node.source, "type.compiler-item", "The compiler does not provide this item.");
                }
            }
            if (const auto* entry = use(file, id); entry && entry->target.binding) {
                record(file, id).packElement = selectedPackElement(*entry);
                if (const auto value = valueBinding(entry); value != deferred) {
                    if (result.table[value].form == TypeForm::ValueArgument) setConstant(file, id, value);
                    record(file, id).builtin = "comptime-value";
                    return result.table[value].parts.front();
                }
                setConstant(file, id, bindingValue(*entry));
            }
            if (const auto* ref = identity(use(file, id))) {
                record(file, id).target = *ref;
                if (const auto* c = index.cImports.external(*ref); c && c->variadic && context != ExpressionUse::Callee)
                    return fail(
                        node.source, "type.c-variadic-value", "A variadic C function can only be called directly.",
                        {}, {{index.cImports.origins.at({ref->file, ref->declaration.index}), "C declaration"}}
                    );
                if (const auto found = owners.find({ref->file, ref->declaration.index}); found != owners.end()) {
                    const auto& members = index.members.at(found->second);
                    const auto* entry = use(file, id);
                    if (entry && entry->name && !memberVisible(members, *entry->name, node.source))
                        return fail(node.source, "type.private-field", "This member is private here.");
                }
            }
            return functionValue(file, id, resolved(use(file, id), false, expected), context);
        }

        inline ID inferLambda(FileID file, ExprID id, const LambdaExpr& lambda) {
            const auto& node = ast(file).exprs[id.index];
            auto callable = signature(file, lambda.result, lambda.parameters, TypeForm::Closure, deferred, SignatureSource::Lambda);
            if (callable == error || callable == deferred) return callable;
            auto pattern = current ? callablePattern(file, lambda.result, lambda.parameters, callable) : callable;
            if (!lambda.captures.items.empty()) {
                auto shape = result.table[callable];
                auto symbolic = result.table[pattern];
                for (const auto& capture : lambda.captures.items) {
                    auto declared = capture.type ? type(file, *capture.type) : inferred;
                    auto value = deferred;
                    const bool deduced = result.table.valueType(declared) == inferred;
                    auto original = capture.type ? writtenPattern(file, *capture.type, declared) : inferred;
                    if (capture.initializer) {
                        value = expression(file, *capture.initializer, {declared, original});
                        if (deduced) original = expressionPattern(file, *capture.initializer);
                    }
                    else if (capture.name) {
                        const auto& uses = names.at(file).uses;
                        auto it = std::ranges::find_if(uses, [&](const auto& u) { return u.node == ASTRef{id} && u.range.begin == capture.name->at.source.begin; });
                        if (it != uses.end()) {
                            value = resolved(&*it, false, deferred);
                            if (deduced) original = bindingPattern(&*it, value);
                        }
                    }
                    const bool mut = capture.type && writtenMutableType(file, *capture.type);
                    const auto binding = bindingType({deduced ? value : declared, original}, mut);
                    shape.captures.push_back(binding.type);
                    symbolic.captures.push_back(binding.pattern);
                    bind(capture.name, binding);
                }
                callable = result.table.intern(std::move(shape));
                pattern = result.table.intern(std::move(symbolic));
            }
            if (current) local.expressionPatterns[patternSite(file, id.index)] = pattern;
            const auto& parts = result.table[callable].parts;
            const auto& patterns = result.table[pattern].parts;
            for (std::size_t i = 0; i < lambda.parameters.items.size(); ++i) {
                const auto& param = lambda.parameters.items[i];
                const Expected parameter{parts[i + 1], patterns[i + 1]};
                bind(param.name, bindingType(parameter, mutableParameter(file, param)));
                for (auto value : param.defaults) checkDefault(file, value, parameter);
            }
            const auto saved = std::exchange(wrapping, false);
            const auto* block = std::get_if<StmtID>(&lambda.body);
            const auto output = block ? generatorType(file, *block, {parts.front(), patterns.front()}, lambda.parameters)
                : GeneratorType{{parts.front(), patterns.front()}, {}};
            const auto savedYield = std::exchange(yielding, output.yielded);
            const auto savedReturn = std::exchange(returnType, output.returned.type);
            auto savedControls = std::exchange(controls, {});
            const auto outerOperandExits = operandExits.size();
            const auto savedPattern = std::exchange(returnPattern, output.returned.pattern);
            auto* savedDefault = std::exchange(evaluatingDefault, nullptr);
            const auto outerReturn = std::exchange(mayReturn, false);
            const auto outerReachable = std::exchange(reachable, true);
            if (block) {
                const auto at = ast(file).stmts[block->index].source;
                const auto fallsThrough = statement(file, *block, returnType);
                if (fallsThrough && returnType.index > inferred.index && result.table[returnType].name != "void" && !index.files.at(file)->hasError(at))
                    fail(closing(at), "type.return-path", "The end of this function is reachable without a return value.");
            } else expression(file, std::get<ExprID>(lambda.body), {returnType, returnPattern});
            yielding = savedYield;
            operandExits.resize(outerOperandExits);
            mayReturn = outerReturn;
            reachable = outerReachable;
            returnPattern = savedPattern;
            evaluatingDefault = savedDefault;
            wrapping = saved;
            controls = std::move(savedControls);
            returnType = savedReturn;
            if (lambda.captures.items.empty()) {
                SemanticType function{TypeForm::ValueArgument, {}, {callable}};
                ConstantFunction target{file, id.index, true};
                if (current && currentID < result.instances.size() && &result.instances[currentID] == current && current->contains(node.source))
                    target.instance = currentID;
                function.function = target;
                TypeTable::FunctionSpelling display{};
                for (const auto& parameter : lambda.parameters.items)
                    display.parameters.emplace_back(parameter.name ? interner.text(parameter.name->symbol) : std::string_view{});
                result.table.constantFunctions.try_emplace(target, std::move(display));
                record(file, id).constantValue = result.table.intern(std::move(function));
            }
            return callable;
        }

        inline ID inferIndex(FileID file, ExprID id, const IndexExpr& subscript, Expected targetType, ExpressionUse context) {
            const auto& node = ast(file).exprs[id.index];
            const auto expected = targetType.type;
            const auto* base = operandName(file, subscript.operand);
            if (const auto pack = packBinding(base); result.table[pack].form == TypeForm::Pack) {
                const auto index = packIndex(file, subscript, pack);
                if (!index) return error;
                record(file, id).packElement = *index;
                const auto element = result.table[pack].parts[*index];
                if (result.table[element].form == TypeForm::ValueArgument) {
                    setConstant(file, id, element);
                    record(file, id).builtin = "comptime-value";
                    return result.table[element].parts.front();
                }
                record(file, subscript.operand).packElement = *index;
                record(file, subscript.operand).type = result.table.valueType(element);
                return result.table.valueType(element);
            }
            const auto container = expression(file, subscript.operand, fixedType(deferred), false, ExpressionUse::Projection);
            const auto& shape = result.table[container];
            if (container == error) return error;
            if (shape.form == TypeForm::TraitImplementation)
                return fail(node.source, "type.operator-operand", "A trait implementation object cannot be indexed.");
            if (shape.form == TypeForm::Nullable) return fail(node.source, "type.nullable-pointer", "Unwrap the nullable pointer before indexing.");
            if (shape.form != TypeForm::Array && shape.form != TypeForm::Slice && shape.form != TypeForm::Pointer) {
                if (shape.name == "^") return container;
                if (container == deferred || shape.form == TypeForm::Parameter) return deferred;
                const auto usize = result.table.primitive("usize");
                const auto index = expression(file, subscript.index, fixedType(usize), false, ExpressionUse::Index);
                if (index == error) return error;
                const auto form = result.table[index].form;
                if (form == TypeForm::TraitImplementation) return fail(node.source, "type.operator-operand", "A trait implementation object cannot be an index.");
                if (checkingDefinitions && !subscript.slice && (index == deferred || form == TypeForm::Parameter)) return deferred;
                const bool slice = subscript.slice || form == TypeForm::Range || form == TypeForm::InclusiveRange;
                if (slice && targetType.operandProbe) {
                    const auto mutableSlice = lookupOperator(node.source, container, "[..]!", 2, 0);
                    if (mutableSlice.ref || mutableSlice.ambiguous) {
                        operandNeedsContext = true;
                        return deferred;
                    }
                }
                const auto& want = result.table[expected];
                if (checkingDefinitions && slice && want.form == TypeForm::Parameter) return deferred;
                const bool mut = slice ? want.form == TypeForm::Slice && result.table[want.parts.front()].form == TypeForm::Mutable : context == ExpressionUse::MutablePlace;
                if (context != ExpressionUse::Projection && !projectionAccess(file, subscript.operand, mut)) return error;
                const auto name = slice ? (mut ? "[..]!" : "[..]") : (mut ? "[]!" : "[]");
                auto match = lookupOperator(node.source, container, name, 2, 0);
                if (!match.ref && !slice && context == ExpressionUse::Projection)
                    match = lookupOperator(node.source, container, "[]!", 2, 0);
                if (match.ambiguous) return fail(node.source, "type.ambiguous-operator", "More than one visible trait supplies this indexing operator.");
                if (match.ref) {
                    const auto argument = slice ? result.table.wrap(TypeForm::Range, usize) : usize;
                    const auto sig = indexOperatorSignature(file, id, match, container, subscript.index, argument);
                    if (sig == error) return error;
                    const auto& signature = result.table[sig];
                    if (signature.parts.size() != 3) return deferred;
                    const auto& ret = result.table[signature.parts.front()];
                    if (ret.form != (slice ? TypeForm::Slice : TypeForm::Pointer))
                        return fail(node.source, "type.index-result", "An index operator must return a pointer and a slice operator must return a slice.");
                    if (slice) {
                        const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[ungroup(file, subscript.index).index].syntax);
                        auto& checked = record(file, id);
                        checked.rangeType = result.table.wrap(TypeForm::Range, usize);
                        if (range && !range->last) {
                            std::optional<Symbol> len;
                            for (std::size_t i = 0; i < interner.size(); ++i)
                                if (interner.text(Symbol{i}) == "len") { len = Symbol{i}; break; }
                            if (!len) return fail(node.source, "type.slice-length", "An open slice needs a `len()` method.");
                            MemberExpr length{subscript.operand, false, {SpelledName{{node.source}, *len}}};
                            const auto sig = memberType(file, id, container, length);
                            if (sig == error) return error;
                            if (checked.receiver != "self" || !checked.target || result.table[sig].parts != std::vector<ID>{usize, container})
                                return fail(node.source, "type.slice-length", "An open slice needs `usize len(self)`.");
                            checked.sliceLength = checked.target;
                            checked.lengthInstance = checked.instance;
                            checked.instance.reset();
                            checked.receiver = {};
                        }
                    }
                    record(file, id).target = match.ref;
                    record(file, id).instance = match.instance;
                    record(file, id).provisionalIndex = checkingDefinitions && !slice && context == ExpressionUse::Projection;
                    return slice ? signature.parts.front() : result.table.valueType(ret.parts.front());
                }
                if (shape.form == TypeForm::Nominal && membersOf(container) && !membersOf(container)->completeBody) return deferred;
                return fail(node.source, "type.index", "This value cannot be indexed or sliced.");
            }
            const bool pointer = shape.form == TypeForm::Pointer;
            const auto& want = result.table[expected];
            const bool mutableSlice = want.form == TypeForm::Slice && result.table[want.parts.front()].form == TypeForm::Mutable;
            if (pointer && pointerAccess(container, node.source) == error) return error;
            const auto offset = pointer ? deferred : result.table.primitive("usize");
            const auto key = expression(file, subscript.index, fixedType(offset), false, ExpressionUse::Index);
            if (key == error) return error;
            const auto form = result.table[key].form;
            const bool slice = subscript.slice || form == TypeForm::Range || form == TypeForm::InclusiveRange;
            if (slice && shape.form == TypeForm::Array && targetType.operandProbe && mutableStorage(file, subscript.operand)) {
                operandNeedsContext = true;
                return deferred;
            }
            const bool writeArray = shape.form == TypeForm::Array && (slice ? mutableSlice : context == ExpressionUse::MutablePlace);
            if (context != ExpressionUse::Projection && !projectionAccess(file, subscript.operand, writeArray)) return error;
            auto element = shape.parts.front();
            if (slice) {
                if (const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[ungroup(file, subscript.index).index].syntax)) {
                    if (pointer && !range->last) return fail(node.source, "type.slice-end", "A pointer slice needs an explicit upper bound.");
                    if (pointer) {
                        for (const auto endpoint : {range->first, range->last}) {
                            if (!endpoint) continue;
                            const auto& checked = record(file, *endpoint);
                            const auto effective = checked.conversions.empty() ? checked.type : checked.conversions.back().target;
                            if (integerType(effective) && !pointerOffset(file, *endpoint, effective)) return error;
                        }
                    }
                    const auto start = range->first ? record(file, *range->first).constantBits : std::optional<std::uint64_t>{0};
                    const auto end = range->last ? record(file, *range->last).constantBits : shape.length;
                    if (!pointer && range->inclusive && end == UINT64_MAX)
                        return fail(node.source, "type.slice-range", "The exclusive upper bound would overflow `usize`.");
                    if (
                        !pointer
                        && end
                        && (
                            (shape.length && (*end > *shape.length || (range->inclusive && *end == *shape.length)))
                            || (start && *start > *end && (!range->inclusive || *start - *end > 1))
                        )
                    )
                        return fail(node.source, "type.slice-range", "These constant slice bounds are out of range.");
                }
                if (shape.form == TypeForm::Array && mutableSlice && mutableStorage(file, subscript.operand))
                    element = result.table.wrap(TypeForm::Mutable, element);
                return result.table.wrap(TypeForm::Slice, element);
            }
            if (key == deferred) return deferred;
            if (!integerType(key)) return fail(node.source, "type.index", "An index must be an integer.");
            if (pointer && !pointerOffset(file, subscript.index, key)) return error;
            const auto value = record(file, subscript.index).constantBits;
            const auto array = shape.form == TypeForm::Array ? record(file, subscript.operand).constantValue : std::nullopt;
            if (shape.length && value && *value >= *shape.length) {
                if (!shortCircuited) return fail(node.source, "type.index-bounds", "The index exceeds the array bounds.");
                record(file, id).unevaluatedConstant = array.has_value();
                return element;
            }
            if (array && value && *value < result.table[*array].elements.size())
                setConstant(file, id, result.table[*array].elements.at(*value));
            if (array && record(file, subscript.index).unevaluatedConstant)
                record(file, id).unevaluatedConstant = true;
            return element;
        }

        inline ID inferMember(FileID file, ExprID id, const MemberExpr& member, ExpressionUse context) {
            const auto& node = ast(file).exprs[id.index];
            const auto owner = expression(file, member.operand, fixedType(deferred), false, member.dereference ? ExpressionUse::Value : ExpressionUse::Projection);
            const auto part = memberType(file, id, owner, member);
            if (record(file, id).builtin == "toBits") {
                if (member.member.arguments) return fail(node.source, "type.argument-count", "This method takes no compile-time arguments.");
                if (context != ExpressionUse::Callee) return fail(node.source, "type.float-bit-call", "Call this built-in method directly.");
            }
            if (part != error && memberValueError(file, id, member, context)) return error;
            if (!member.dereference && context != ExpressionUse::Projection && part != error) {
                const auto& checked = record(file, id);
                if (!checkingDefinitions || part != deferred || checked.target || context == ExpressionUse::MutablePlace) {
                    const bool mut = context == ExpressionUse::MutablePlace || checked.receiver == "self!";
                    if (!projectionAccess(file, member.operand, mut)) return error;
                }
            }
            const auto* fields = membersOf(owner);
            const auto value = record(file, member.operand).constantValue;
            const auto target = record(file, id).target;
            const auto form = result.table[owner].form;
            if (value && part != error && member.member.name && (form == TypeForm::Range || form == TypeForm::InclusiveRange)) {
                const auto word = interner.text(member.member.name->symbol);
                if (word == "start" || word == "end") setConstant(file, id, result.table[*value].elements.at(word == "end"));
            }
            if (value && target && fields && !fields->enumeration && !member.dereference) {
                const auto it = std::ranges::find_if(fields->fields, [&](const auto& f) { return f == *target; });
                if (it != fields->fields.end()) setConstant(file, id, result.table[*value].elements.at(it - fields->fields.begin()));
            }
            return part;
        }

        inline ID inferPostfix(FileID file, ExprID id, const PostfixExpr& postfix) {
            const auto& node = ast(file).exprs[id.index];
            const auto op = interner.text(postfix.operation);
            const auto value = expression(
                file,
                postfix.operand,
                fixedType(deferred),
                false,
                mutablePostfix(op) ? ExpressionUse::MutablePlace : ExpressionUse::Value
            );
            if (value == error || value == deferred) return value;
            if (op == "!") {
                if (category(file, postfix.operand) == ValueCategory::Prvalue)
                    return fail(node.source, "type.prvalue-marker", "A prvalue already grants mutable access.");
                return value;
            }
            const auto& shape = result.table[value];
            if (op == "??") return shape.form == TypeForm::Nullable ? shape.parts.front() : fail(node.source, "type.null-unwrap", "Only nullable values can be unwrapped with `??`.");
            if (op == "++" || op == "--") {
                if (auto selected = operatorExpression(file, id, op, value)) return *selected;
                if (needsTypeInformation(value)) return deferred;
                if (!TypeTable::width(shape.name) || category(file, postfix.operand) != ValueCategory::Place)
                    return fail(node.source, "type.increment", "Increment and decrement require a numeric place.");
                return result.table.primitive("void");
            }
            return deferred;
        }

        inline ID inferPrefix(FileID file, ExprID id, const PrefixExpr& prefix, Expected targetType, ExpressionUse context, LiteralEvaluator& constants) {
            const auto& node = ast(file).exprs[id.index];
            const auto expected = targetType.type;
            const auto op = interner.text(prefix.operation);
            if (op == "dup") return expression(file, prefix.operand, targetType);
            if (op == "&") {
                auto value = expression(file, prefix.operand);
                if (value != error && value != deferred && category(file, prefix.operand) != ValueCategory::Place)
                    return fail(node.source, "type.address-place", "Taking an address requires a place.");
                const auto* post = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, prefix.operand).index].syntax);
                if (post && interner.text(post->operation) == "!") value = result.table.wrap(TypeForm::Mutable, value);
                const auto pointer = result.table.wrap(TypeForm::Pointer, value);
                if (pointer.index > inferred.index) if (auto place = staticPlace(file, prefix.operand)) {
                    SemanticType address{TypeForm::ValueArgument, {}, {pointer}};
                    address.address = std::move(place);
                    record(file, id).constantValue = result.table.intern(std::move(address));
                }
                return pointer;
            }
            if (op == "*") {
                const auto pointer = expression(file, prefix.operand);
                if (pointer == error || result.table[pointer].name == "^") return pointer;
                const auto& shape = result.table[pointer];
                if (shape.form == TypeForm::Nullable) return fail(node.source, "type.nullable-pointer", "Unwrap the pointer before dereferencing it.");
                if (result.table.pointedTrait(pointer) != deferred)
                    return fail(node.source, "type.trait-dereference", "A trait pointer only supports member access with `->`.");
                if (shape.form == TypeForm::Pointer) return valueTypeAt(shape.parts.front(), node.source);
                return needsTypeInformation(pointer) ? deferred : fail(node.source, "type.dereference", "Dereferencing requires a pointer.");
            }
            if (op == "~") {
                const bool marker = context == ExpressionUse::Consuming;
                const auto value = expression(file, prefix.operand);
                if (value == error) return error;
                if (category(file, prefix.operand, marker) == ValueCategory::Prvalue)
                    return fail(node.source, "type.void-place", marker ? "The `~` marker requires a named place." : "Voiding requires a place.");
                return marker ? value : result.table.primitive("void");
            }
            if (op == "!") {
                const auto type = expression(file, prefix.operand);
                if (integerType(type) || result.table[type].name == "bool")
                    record(file, id).unevaluatedConstant = record(file, prefix.operand).unevaluatedConstant;
                if (integerType(type)) {
                    const auto bits = record(file, prefix.operand).constantBits;
                    if (bits) record(file, id).constantBits = ~*bits & IntegerValue{TypeTable::width(result.table[type].name), false}.mask();
                }
                const auto& name = result.table[type].name;
                if (name == "bool") {
                    if (const auto bits = record(file, prefix.operand).constantBits) record(file, id).constantBits = !*bits;
                    return type;
                }
                if (type == error) return error;
                if (result.table[type].form == TypeForm::TraitImplementation || result.table[type].form == TypeForm::Nullable) {
                    if (auto bits = knownCondition(file, prefix.operand)) record(file, id).constantBits = !*bits;
                    return result.table.primitive("bool");
                }
                if (TypeTable::width(name) && !name.starts_with('f')) return type;
                if (auto value = operatorExpression(file, id, op, type)) return *value;
                return condition(file, prefix.operand, type);
            }
            if (op == "+" || op == "-") {
                if (op == "-") if (auto suffix = constants.signedSuffix(prefix.operand); !suffix.empty())
                    return constants.number(id, expected, suffix);
                auto value = expression(file, prefix.operand);
                const auto& shape = result.table[value];
                if (value == error) return error;
                if (auto selected = operatorExpression(file, id, op, value)) return *selected;
                if (!TypeTable::width(shape.name)) {
                    if (value == deferred || shape.form == TypeForm::Parameter) return deferred;
                    if (shape.name == "^") return value;
                    return fail(node.source, "type.unary-operator", "This unary operator requires a numeric operand.");
                }
                if (op == "-" && shape.name.front() == 'u')
                    return fail(node.source, "type.unsigned-negation", "Unary minus requires a signed integer or floating-point operand.");
                if (auto bits = record(file, prefix.operand).constantBits; bits && integerType(value)) {
                    IntegerValue integer{TypeTable::width(shape.name), shape.name.starts_with('i')};
                    if (op == "-" && *bits == integer.sign() && !wrapping)
                        return constantOperationFailure(file, id, value, "type.integer-operation", "This constant negation exceeds its integer range.");
                    record(file, id).constantBits = op == "-" ? (std::uint64_t{0} - *bits) & integer.mask() : *bits;
                }
                else if (bits && shape.name.starts_with('f')) {
                    const auto sign = std::uint64_t{1} << (TypeTable::width(shape.name) - 1);
                    record(file, id).constantBits = op == "-" ? *bits ^ sign : *bits;
                }
                record(file, id).unevaluatedConstant = record(file, prefix.operand).unevaluatedConstant;
                return value;
            }
            return deferred;
        }

        inline ID infer(FileID file, ExprID id, Expected targetType, ExpressionUse context) {
            const auto expected = targetType.type;
            const auto& node = ast(file).exprs[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorExpr>(syntax)) return error;
            if (targetType.operandProbe && !std::holds_alternative<GroupExpr>(syntax)) {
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
                    return LiteralTyper{result.table, result.diagnostics, node.source, record(file, id)}.quoted(token, kind == TokenKind::Character, expected);
                if (token == "void") {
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
                if (base && base->target.kind == "pack" && !base->expansion) return packLength(file, path->base, path->segment, &record(file, id));
            }
            if (std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<PathExpr>(syntax))
                return inferName(file, id, targetType, context);
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) {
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
            if (const auto* call = std::get_if<CallExpr>(&syntax)) return callType(file, id, *call, targetType);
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
                if (range->first && range->last && type.index > inferred.index) {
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
            if (const auto* subscript = std::get_if<IndexExpr>(&syntax))
                return inferIndex(file, id, *subscript, targetType, context);
            if (const auto* member = std::get_if<MemberExpr>(&syntax))
                return inferMember(file, id, *member, context);
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax))
                return inferPostfix(file, id, *postfix);
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax))
                return inferPrefix(file, id, *prefix, targetType, context, constants);
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return conversion(file, id, *cast, targetType);
            if (const auto* construct = std::get_if<ConstructionExpr>(&syntax)) {
                auto target = typeArgument(file, construct->constructor);
                const auto value = expression(file, construct->initializer, {target, writtenPattern(file, construct->constructor, target)});
                record(file, id).constantValue = record(file, construct->initializer).constantValue;
                return value;
            }
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) return initializer(file, id, *init, targetType);
            if (const auto* assign = std::get_if<AssignmentExpr>(&syntax)) {
                const auto op = interner.text(assign->operation);
                const auto left = expression(file, assign->left, fixedType(deferred), false, ExpressionUse::MutablePlace);
                if (left == error) return error;
                if (left != deferred && category(file, assign->left) != ValueCategory::Place)
                    return fail(node.source, "type.assignment-place", "The left operand of an assignment must be a place.");
                if (left == deferred) return deferred;
                if (op == "=" || op == ":=") {
                    if (expression(file, assign->right, {left, expressionPattern(file, assign->left)}) == error) return error;
                }
                else {
                    const auto value = binaryType(file, id, assign->left, assign->right, op.substr(0, op.size() - 1), left);
                    record(file, id).constantBits.reset();
                    if (value == error || value == deferred) return value;
                    if (!result.table.accepts(left, value, false))
                        return fail(node.source, "type.mismatch", "The operator result cannot be assigned back to this place.");
                }
                return result.table.primitive("void");
            }
            if (const auto* test = std::get_if<ComparisonExpr>(&syntax)) return comparison(file, id, *test);
            if (const auto* match = std::get_if<MatchExpr>(&syntax)) {
                const auto source = expression(file, match->scrutinee, fixedType(deferred), false, ExpressionUse::Consuming);
                return matchType(file, id, match->body, {source, expressionPattern(file, match->scrutinee)}, targetType, context == ExpressionUse::Discarded, match->label);
            }
            if (const auto* unwrap = std::get_if<UnwrapExpr>(&syntax)) return unwrapType(file, id, *unwrap);
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                // At a generic declaration the condition has no concrete arguments yet.
                // Checking either arm here could diagnose code that all instances discard.
                if (evaluatingDefault && !current && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source)) {
                    evaluatingDefault->pendingCondition = true;
                    return deferred;
                }
                const auto [known, pending] = chooseBranch(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                if (pending) return deferred;
                if (checkingDefinitions && !known && expected.index <= inferred.index
                    && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source) && !runtimeInput(file, branch->head.condition))
                    record(file, id).instanceSelectedBranch = true;
                controls.push_back({ControlKind::Value, branch->label, {id}, targetType});
                if (known) {
                    const auto chosen = *known ? branch->thenBranch : branch->otherwise;
                    const auto actual = branchType(file, chosen, targetType, false, context);
                    if (const auto* expr = std::get_if<ExprID>(&chosen)) {
                        setConstant(file, id, knownValue(file, *expr, actual));
                        record(file, id).unevaluatedConstant = record(file, *expr).unevaluatedConstant;
                        record(file, id).selectedBranch = *expr;
                    }
                    finishBranches(file, actual);
                    if (current && dependsOnParameter(ast(file).exprs[branch->head.condition.index].source)
                        && targetType.type.index <= inferred.index)
                        local.expressionPatterns[patternSite(file, id.index)] = deferred;
                    return actual;
                }
                auto a = branchType(file, branch->thenBranch, targetType, false, context);
                const auto saved = std::exchange(runtimeElseIf, Site{file, bodyRange(file, branch->otherwise).begin});
                auto b = branchType(file, branch->otherwise, targetType, false, context);
                runtimeElseIf = saved;
                const auto common = commonResult(node.source, a, b, expected);
                finishBranches(file, common);
                return common;
            }
            return deferred;
        }

        inline void finishBranches(FileID file, ID common) {
            if (common != deferred && common != inferred && common != error && result.table[common].name != "^") {
                const auto& frame = controls.back();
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

        inline ID branchType(FileID file, BodySyntax body, Expected expected, bool discarded, ExpressionUse context = ExpressionUse::Value) {
            if (const auto* expr = std::get_if<ExprID>(&body)) {
                if (!discarded) controls.back().values.push_back(*expr);
                const auto use = discarded ? ExpressionUse::Discarded : ExpressionUse::Value;
                const auto actual = expression(file, *expr, discarded || expected.type == inferred ? fixedType(deferred) : expected, false, context == ExpressionUse::Index ? context : use);
                return convertedType(file, *expr, actual);
            }
            const auto stmt = std::get<StmtID>(body);
            const auto saved = controls.back();
            controls.back().exits = false;
            controls.back().value = deferred;
            bool normal = statement(file, stmt, returnType);
            const auto branch = controls.back();
            controls.back().value = saved.value;
            controls.back().exits |= saved.exits;
            if (!discarded && normal) return fail(closing(ast(file).stmts[stmt.index].source), "type.branch-value", "A path through this block ends without a value.");
            if (!normal && !branch.exits) return result.table.primitive("^");
            return discarded ? result.table.primitive("void") : branch.value;
        }

        inline ID matchType(
            FileID file,
            ExprID id,
            const MatchBody& body,
            Expected scrutinee,
            Expected expected,
            bool discarded,
            std::optional<SpelledName> label,
            const std::vector<DeclarationRef>* failures = nullptr
        ) {
            const auto source = scrutinee.type;
            if (source == error || source == deferred || result.table[source].name == "^") return source;
            const auto* members = membersOf(source);
            if (members && (!members->completeBody || !concreteType(source))) return deferred;
            const bool enumeration = members && members->enumeration;
            if ((!integerType(source) && !enumeration) || (enumeration && enumTag(*members) == result.table.primitive("void")))
                return fail(body.at.source, "type.match-source", "Match an integer or a tagged enum.");
            std::set<std::size_t> remaining;
            if (enumeration) for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                if (!failures || std::ranges::any_of(*failures, [&](auto ref) { return ref == *identityOf(target); })) remaining.insert(name.index);
            }
            const auto& name = result.table[source].name;
            const IntegerValue integer{enumeration ? 64 : TypeTable::width(name), !enumeration && name.starts_with('i')};
            IntegerCoverage coverage;
            bool exhaustive = false, valid = true, normal = false;
            ID answer = result.table.primitive("^");
            controls.push_back({discarded ? ControlKind::Statement : ControlKind::Value, label, {id}, expected});
            auto& patterns = record(file, id).patterns;
            patterns.clear();
            for (std::size_t i = 0; i < body.arms.size(); ++i) {
                const auto& arm = body.arms[i];
                if (arm.otherwise) {
                    if (exhaustive) fail(arm.at.source, "type.unreachable-pattern", "Earlier patterns already cover every value.");
                    exhaustive = true;
                }
                ID bound = deferred;
                for (auto pattern : arm.patterns) {
                    const auto& p = ast(file).patterns[pattern.index];
                    const auto* item = std::get_if<OperandPattern>(&p.syntax);
                    if (!item) { valid = false; continue; }
                    auto expr = item->expression;
                    TypedPattern info{pattern, i};
                    if (enumeration) {
                        const auto* call = std::get_if<CallExpr>(&ast(file).exprs[expr.index].syntax);
                        const auto callee = call ? call->callee : expr;
                        const auto* entry = use(file, callee);
                        if (!entry || !entry->name) {
                            if (!std::holds_alternative<GroupExpr>(ast(file).exprs[callee.index].syntax))
                                fail(p.source, "type.variant-pattern", "Use a variant of the matched enum.");
                            valid = false;
                            continue;
                        }
                        const auto found = members->names.find(*entry->name);
                        if (
                            found == members->names.end()
                            || found->second.kind != "variant"
                            || (identity(entry) && *identity(entry) != *identityOf(found->second))
                        ) {
                            fail(p.source, "type.variant-pattern", "Use a variant of the matched enum.");
                            valid = false; continue;
                        }
                        const auto ref = *identityOf(found->second);
                        info.variant = ref;
                        if (failures && std::ranges::none_of(*failures, [&](auto item) { return item == ref; })) {
                            fail(p.source, "type.failure-pattern", "Only failure variants can be matched here.");
                            valid = false; continue;
                        }
                        if (!remaining.erase(entry->name->index)) fail(p.source, "type.unreachable-pattern", "An earlier pattern already handles this variant.");
                        if (call) {
                            const auto& v = variantItem(ref);
                            if (!v.payload) fail(p.source, "type.pattern-payload", "This variant has no payload to bind.");
                            else if (call->arguments.items.size() == 1 && call->arguments.items.front().value) {
                                auto arg = *call->arguments.items.front().value;
                                if (const auto* binding = std::get_if<NameExpr>(&ast(file).exprs[arg.index].syntax); binding && binding->name) {
                                    info.binding = binding->name->at.source;
                                    const auto payload = memberTypes(scrutinee, type(ref.file, *v.payload));
                                    info.payload = payload.type;
                                    if (bound != deferred && bound != info.payload) fail(p.source, "type.pattern-binding", "The alternatives bind different payload types.");
                                    bound = info.payload;
                                    bind(binding->name, payload);
                                }
                            }
                        }
                        exhaustive |= remaining.empty();
                    }
                    else {
                        const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[expr.index].syntax);
                        const auto number = [&](ExprID value) -> std::optional<std::uint64_t> {
                            auto actual = expression(file, value, fixedType(source));
                            if (actual == error) return {};
                            auto bits = record(file, value).constantBits;
                            if (!bits && actual != deferred) fail(p.source, "type.constant-pattern", "An integer pattern must be compile-time known.");
                            if (bits && integer.signedType) *bits ^= integer.sign();
                            return bits;
                        };
                        auto low = range ? (range->first ? number(*range->first) : std::optional<std::uint64_t>{0}) : number(expr);
                        auto high = range ? (range->last ? number(*range->last) : std::optional{integer.mask()}) : low;
                        if (!low || !high) { valid = false; continue; }
                        const bool exclusive = range && range->last && !range->inclusive;
                        if ((exclusive && *high == 0) || !coverage.insert(*low, *high - exclusive))
                            fail(p.source, "type.unreachable-pattern", "This pattern matches no remaining values.");
                        exhaustive |= coverage.covers(0, integer.mask());
                    }
                    patterns.push_back(info);
                }
                auto value = branchType(file, arm.body, expected, discarded);
                if (!discarded) answer = commonResult(arm.at.source, answer, value, expected.type);
                normal |= result.table[value].name != "^";
            }
            finishBranches(file, discarded ? deferred : answer);
            if (!exhaustive && valid) return fail(closing(body.at.source), "type.match-exhaustive", "The match must cover every possible value.");
            return discarded ? result.table.primitive(normal || !exhaustive ? "void" : "^") : answer;
        }

        inline ID unwrapType(FileID file, ExprID id, const UnwrapExpr& unwrap) {
            const auto at = ast(file).exprs[id.index].source;
            const auto source = expression(file, unwrap.operand);
            auto& failures = record(file, id).failures;
            failures.clear();
            const Expected input{source, expressionPattern(file, unwrap.operand)};
            const auto success = successType(at, input, failures);
            const auto payload = success.type;
            if (payload == error || payload == deferred) return payload;
            if (current) local.expressionPatterns[patternSite(file, id.index)] = success.pattern;
            const auto& handler = unwrap.handler;
            if (handler.match) {
                if (result.table[source].form == TypeForm::Nullable)
                    return fail(handler.match->arms.empty() ? handler.at.source : handler.match->arms.front().at.source, "type.unwrap-match", "A nullable value has no failure variants to match.", "Write a block handler after `else`.");
                if (matchType(file, id, *handler.match, input, success, result.table[payload].name == "void", {}, &failures) == error) return error;
            }
            else if (handler.block) {
                const bool hasPayload = result.table[payload].name != "void";
                controls.push_back({hasPayload ? ControlKind::Value : ControlKind::PayloadlessHandler, {}, {id}, success});
                const bool fallsThrough = statement(file, *handler.block, returnType);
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
                    const auto type = expression(file, *handler.value, {returnType, returnPattern});
                    if (reachable && result.table[type].name != "^") mayReturn = true;
                }
                else if (op == "return" && returnType != deferred && result.table[returnType].name != "void") {
                    if (failures.empty()) {
                        if (result.table[returnType].form != TypeForm::Nullable) return fail(handler.at.source, "type.unwrap-return", "The function cannot forward a `null` value.");
                    }
                    else {
                        std::vector<DeclarationRef> targets;
                        if (successType(handler.at.source, {returnType, returnPattern}, targets).type == error) return error;
                        for (auto failure : failures) {
                            const auto& v = variantItem(failure);
                            const bool found = std::ranges::any_of(
                                targets,
                                [&](auto ref) {
                                    const auto& target = variantItem(ref);
                                    return v.name
                                        && target.name
                                        && v.name->symbol == target.name->symbol
                                        && v.payload.has_value() == target.payload.has_value()
                                        && (!v.payload || result.table.accepts(type(ref.file, *target.payload), type(failure.file, *v.payload), false));
                                }
                            );
                            if (!found) return fail(handler.at.source, "type.unwrap-return", "The return type has no compatible failure variant.");
                        }
                    }
                }
                else if (op == "break" || op == "continue") record(file, id).exit = checkExit(file, handler.at.source, handler.label, handler.value, op == "continue");
            }
            else if (handler.value && expression(file, *handler.value, success) == error) return error;
            return payload;
        }

        inline ID formatPiece(const FormatPieceArgument& piece, const GenericFunction& generic, const std::vector<ID>& values,
            std::size_t slot, std::optional<ID> owner, std::optional<ID> trait) {
            const auto& parameter = result.table[generic.parameters[slot]];
            if (parameter.form != TypeForm::ValueParameter)
                return fail(piece.source, "type.argument-type", "A formatted text piece is a compile-time value.");
            const auto expected = specializeMember(substitute(generic, parameter.parts.front(), values), owner, trait);
            if (expected.index <= inferred.index) return expected;
            TypedExpression checked;
            const auto actual = LiteralTyper{result.table, result.diagnostics, piece.source, checked}.quoted(piece.literal, false, expected);
            if (actual == error) return error;
            if (!result.table.accepts(expected, actual, true) || !checked.constantValue || result.table[expected].form == TypeForm::Slice)
                return mismatch(piece.source, expected, actual);
            return *checked.constantValue;
        }

        inline std::optional<NormalizedCall> normalizeCall(FileID file, const Arguments& source) {
            NormalizedCall result{Arguments{source.at, {}, source.errors}, {}};
            bool named = false;
            for (const auto& item : source.items) {
                named |= item.name.has_value();
                const auto* format = item.value ? std::get_if<FormatExpr>(&ast(file).exprs[item.value->index].syntax) : nullptr;
                if (!format) {
                    if (!item.expansion || !item.value) {
                        result.arguments.items.push_back(item);
                        result.frames.push_back(expansionContext());
                    }
                    else {
                        if (named) {
                            fail(item.at.source, "type.positional-argument-order", "Positional arguments must precede named arguments.");
                            return {};
                        }
                        const auto frames = expand(item.at.source);
                        if (!frames) return {};
                        auto expanded = item;
                        expanded.expansion = false;
                        for (const auto& frame : *frames) {
                            result.arguments.items.push_back(expanded);
                            result.frames.push_back(frame);
                        }
                    }
                    continue;
                }
                if (named || !result.pieces.empty()) {
                    fail(item.at.source, "type.formatted-argument", named ? "A formatted string must be a positional argument." : "A call can have only one formatted string.");
                    return {};
                }
                const auto opening = interner.text(format->opening);
                const bool raw = opening.contains('r') || opening.contains('#');
                auto start = item.at.source;
                start.begin += interner.text(format->opening).size();
                start.end = start.begin;
                auto text = raw ? std::string("r\"") : std::string("\"");
                const auto append = [&] {
                    const auto literal = text + '"';
                    result.pieces.push_back({start, literal, raw ? std::string(opening.substr(1)) + text.substr(2) + '"'
                        + std::string(std::ranges::count(opening, '#'), '#') : literal});
                    text = raw ? "r\"" : "\"";
                };
                for (const auto& piece : format->pieces) {
                    if (const auto* literal = std::get_if<FormatText>(&piece)) {
                        start.end = literal->at.source.end;
                        const auto spelling = interner.text(literal->spelling);
                        for (std::size_t i = 0; i < spelling.size(); ++i) {
                            text += spelling[i];
                            if (!raw && spelling[i] == '\\' && i + 1 < spelling.size()) {
                                // A Unicode escape owns its braces. Leave doubled
                                // literal braces to the formatted string here.
                                text += spelling[++i];
                                if (spelling[i] == 'u' && i + 1 < spelling.size() && spelling[i + 1] == '{')
                                    do { text += spelling[++i]; } while (i + 1 < spelling.size() && spelling[i] != '}');
                            }
                            else if ((spelling[i] == '{' || spelling[i] == '}') && i + 1 < spelling.size() && spelling[i + 1] == spelling[i]) ++i;
                        }
                    }
                    else {
                        const auto& hole = std::get<Interpolation>(piece);
                        append();
                        result.arguments.items.push_back({hole.at, {}, hole.expression, false, false, hole.errors});
                        result.frames.push_back(expansionContext());
                        start.begin = start.end = hole.at.source.end;
                    }
                }
                append();
            }
            return result;
        }

        inline ID nestedCallType(FileID file, ExprID id, DeductionMode mode) {
            id = ungroup(file, id);
            const auto& call = std::get<CallExpr>(ast(file).exprs[id.index].syntax);
            const auto actual = callType(file, id, call, fixedType(deferred), mode);
            if (actual != deferred) record(file, id).type = actual;
            return actual;
        }

        template<typename Apply>
        inline bool argumentTrial(Apply apply) {
            return checkingTrial([&](TypeChecker& trial) {
                return apply(trial).index > inferred.index
                    && std::ranges::none_of(trial.result.diagnostics, [](const Diagnostic& diagnostic) {
                        return diagnostic.severity == DiagnosticSeverity::Error;
                    });
            });
        }

        inline bool writtenTraitCombination(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                const auto& syntax = ast(file).types[id->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) return writtenTraitCombination(file, group->type);
                return std::holds_alternative<TraitCombinationType>(syntax) || std::holds_alternative<TraitFoldType>(syntax);
            }
            const auto id = ungroup(file, std::get<ExprID>(operand));
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) return writtenTraitCombination(file, wrapped->type);
            if (const auto* fold = std::get_if<FoldExpr>(&syntax)) {
                const auto op = interner.text(fold->operation);
                if (op != "|" && op != "&") return false;
                if (const auto* pattern = std::get_if<ExprID>(&fold->operand)) return namesType(file, *pattern);
                return true;
            }
            const auto* binary = std::get_if<BinaryExpr>(&syntax);
            if (!binary) return false;
            const auto op = interner.text(binary->operation);
            return (op == "|" || op == "&")
                && (namesType(file, binary->left) || writtenTraitCombination(file, binary->left))
                && (namesType(file, binary->right) || writtenTraitCombination(file, binary->right));
        }

        inline bool comptimeKind(FileID file, TypeOrExpr operand, ID parameter) {
            const auto& want = result.table[parameter];
            const auto* expr = std::get_if<ExprID>(&operand);
            const auto* name = expr ? use(file, ungroup(file, *expr)) : use(file, std::get<TypeID>(operand));
            const auto* ref = identity(name);
            bool trait = writtenTraitCombination(file, operand);
            if (ref) {
                const auto& node = syntaxOf(*ref);
                const auto* alias = std::get_if<AliasDecl>(&node);
                trait |= std::holds_alternative<TraitDecl>(node) || (alias && alias->trait);
            }
            if (const auto pack = packBinding(name); pack != deferred) {
                const auto form = result.table[pack].form;
                if (form == TypeForm::ValueArgument || form == TypeForm::ValueParameter || form == TypeForm::ValueExpression)
                    return want.form == TypeForm::ValueParameter;
                trait |= form == TypeForm::Trait || form == TypeForm::TraitCombination;
            }
            if (name && name->target.binding) {
                const auto& bindings = lexicalBindings(*name);
                const auto found = bindings.find({name->target.binding->file, name->target.binding->begin});
                if (found != bindings.end()) {
                    const auto bound = specializeBinding(found->second, name->range);
                    const auto form = result.table[bound].form;
                    trait |= traitKindParameters.contains(bound) || form == TypeForm::Trait || form == TypeForm::TraitCombination;
                }
            }
            const bool typeKind = trait || !expr || namesType(file, *expr);
            if (expr && std::holds_alternative<LiteralExpr>(ast(file).exprs[expr->index].syntax) &&
                interner.text(std::get<LiteralExpr>(ast(file).exprs[expr->index].syntax).spelling) == "void")
                return !traitKindParameters.contains(parameter);
            if (want.form == TypeForm::ValueParameter) return !typeKind;
            return typeKind && traitKindParameters.contains(parameter) == trait;
        }

        inline std::optional<ID> explicitArguments(
            FileID file,
            const ComptimeArgumentList& list,
            const ComptimeParameterList& params,
            const GenericFunction& generic,
            std::vector<ID>& types,
            std::vector<bool>& fixed,
            std::optional<ID> owner = {},
            std::optional<ID> trait = {},
            std::vector<PendingComptimeArgument>* pending = nullptr,
            std::vector<ID>* patterns = nullptr,
            const std::vector<FormatPieceArgument>& pieces = {},
            std::vector<ValueSpelling>* spellings = nullptr
        ) {
            // On a method, only the trailing parameters are named by this list.
            // Keep the outer slots available to substitute dependent value types.
            const auto offset = types.size() - params.items.size();
            std::vector<ComptimeArgument> arguments;
            std::vector<const ComptimeArgument*> original;
            std::vector<ExpansionFrame> frames;
            std::vector<const FormatPieceArgument*> text;
            const auto append = [&](const ComptimeArgument& arg, const ComptimeArgument* from, ExpansionFrame frame,
                const FormatPieceArgument* piece = nullptr) {
                arguments.push_back(arg);
                original.push_back(from);
                frames.push_back(std::move(frame));
                text.push_back(piece);
            };
            bool sawNamed = false;
            for (const auto& item : list.items) {
                const auto* arg = std::get_if<ComptimeArgument>(&item);
                if (!arg) return deferred;
                sawNamed |= arg->name.has_value();
                if (arg->expansion) {
                    if (!arg->value) return error;
                    const auto at = arg->at.source;
                    if (sawNamed) return fail(at, "type.positional-argument-order", "Positional arguments must precede named arguments.");
                    const auto count = result.diagnostics.size();
                    const auto expanded = expand(at);
                    if (!expanded) return result.diagnostics.size() == count ? deferred : error;
                    for (const auto& frame : *expanded) append(*arg, arg, frame);
                }
                else append(*arg, arg, expansionContext());
            }
            for (const auto& piece : pieces) append({{piece.source}, {}, {}, false, false, {}},
                nullptr, expansionContext(), &piece);
            const auto sourceSpelling = [&](std::size_t item) -> ValueSpelling {
                if (text[item]) return {text[item]->spelling};
                return arguments[item].value ? literalSpelling(file, *arguments[item].value) : ValueSpelling{};
            };
            const auto formattedValue = [&](std::size_t item, std::size_t slot) {
                const auto& parameter = result.table[generic.parameters[slot]];
                if (parameter.form == TypeForm::ValueParameter && substitute(generic, parameter.parts.front(), types) == deferred) {
                    for (std::size_t j = offset; j < slot; ++j) {
                        if (types[j] != deferred || !fixed[j] || params.items[j - offset].defaults.empty()) continue;
                        types[j] = defaultArgument(params, generic, types, j, owner, trait);
                        if (types[j] == error) return error;
                    }
                }
                return formatPiece(*text[item], generic, types, slot, owner, trait);
            };
            std::vector<const ComptimeArgument*> supplied(types.size());
            if (std::ranges::any_of(params.items, &ComptimeParameter::pack)) {
                std::vector<std::size_t> slots(arguments.size());
                const auto limit = namedSuffix(arguments, params, slots, fixed, offset);
                if (!limit) return error;
                const auto count = static_cast<std::size_t>(std::ranges::find_if(arguments, [](const auto& a) { return a.name.has_value(); }) - arguments.begin());
                std::vector<ArgumentSlot> available;
                std::vector<bool> defaults;
                for (std::size_t i = 0; i < *limit; ++i) available.push_back({params.items[i].pack, true});
                for (const auto& arg : arguments) defaults.push_back(arg.useDefault);
                std::map<std::pair<std::size_t, std::size_t>, bool> compatibility;
                const auto plan = distributePrefix(available, count, defaults, [&](std::size_t slot, std::size_t arg, std::size_t, bool started) {
                    const auto id = generic.parameters[offset + slot];
                    if (arguments[arg].useDefault) return !started && !params.items[slot].defaults.empty();
                    const auto [entry, fresh] = compatibility.try_emplace({slot, arg});
                    if (!fresh) return entry->second;
                    const auto& parameter = result.table[id];
                    if (text[arg] ? parameter.form != TypeForm::ValueParameter :
                        !arguments[arg].value || !inExpansion(frames[arg], [&] { return comptimeKind(file, *arguments[arg].value, id); }))
                        return false;
                    if (parameter.form != TypeForm::ValueParameter) return entry->second = true;
                    const auto want = specializeMember(substitute(generic, parameter.parts.front(), types), owner, trait);
                    if (!concreteType(want)) return entry->second = true;
                    if (text[arg]) return entry->second = compatibleQuote(text[arg]->literal, false, want, true);
                    const auto expr = std::get<ExprID>(*arguments[arg].value);
                    const auto bound = inExpansion(frames[arg], [&] { return valueBinding(use(file, ungroup(file, expr))); });
                    if (result.table[bound].form == TypeForm::ValueArgument)
                        return entry->second = result.table.accepts(want, result.table[bound].parts.front(), true);
                    if (const auto compatible = compatibleLiteral(file, expr, want, true))
                        return entry->second = *compatible;
                    entry->second = argumentTrial([&](TypeChecker& trial) {
                        return trial.inExpansion(frames[arg], [&] {
                            return trial.comptimeArgument(file, expr, generic, types, offset + slot, owner, trait);
                        });
                    });
                    return entry->second;
                });
                if (plan.result != ArgumentDistribution::Unique) {
                    const auto at = count ? arguments[plan.conflict].at.source : list.at.source;
                    return fail(at, plan.result == ArgumentDistribution::None ? "type.argument-distribution" : "type.argument-ambiguity",
                        plan.result == ArgumentDistribution::None ? "These compile-time arguments cannot be assigned to the parameters."
                        : "These compile-time arguments can be assigned to more than one parameter. Name a parameter to resolve the ambiguity.");
                }
                std::copy(plan.slots.begin(), plan.slots.end(), slots.begin());
                std::vector<std::vector<std::size_t>> received(params.items.size());
                for (std::size_t i = 0; i < slots.size(); ++i) received[slots[i]].push_back(i);
                for (std::size_t i = 0; i < received.size(); ++i) {
                    const auto slot = offset + i;
                    if (received[i].empty()) continue;
                    fixed[slot] = true;
                    const auto first = received[i].front();
                    if (arguments[first].useDefault) {
                        if (params.items[i].defaults.empty())
                            return fail(arguments[first].at.source, "type.argument-default", "This compile-time parameter has no default.");
                        continue;
                    }
                    std::vector<ID> elements;
                    for (const auto item : received[i]) {
                        if (spellings) {
                            if (params.items[i].pack) (*spellings)[slot].elements.push_back(sourceSpelling(item));
                            else (*spellings)[slot] = sourceSpelling(item);
                        }
                        const auto& parameter = result.table[generic.parameters[slot]];
                        if (text[item]) elements.push_back(formattedValue(item, slot));
                        else if (arguments[item].value) {
                            const auto operand = *arguments[item].value;
                            if (!params.items[i].pack && pending && parameter.form == TypeForm::ValueParameter
                                && substitute(generic, parameter.parts.front(), types) == deferred) {
                                // Keep the original AST argument alive until deduction is complete.
                                pending->resize(types.size());
                                (*pending)[slot] = {original[item], frames[item]};
                                break;
                            }
                            elements.push_back(inExpansion(frames[item], [&] {
                                return comptimeArgument(file, operand, generic, types, slot, owner, trait, arguments[item].expansion);
                            }));
                        }
                        if (!elements.empty() && elements.back().index <= inferred.index) return elements.back();
                    }
                    if (params.items[i].pack) types[slot] = result.table.pack(std::move(elements));
                    else if (!elements.empty()) types[slot] = elements.front();
                }
                return {};
            }
            std::vector<std::size_t> frameOf(types.size(), arguments.size());
            bool named = false;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                const auto slot = argumentSlot(arg, i, named, &params, fixed, offset);
                if (!slot) return error;
                if (arg.useDefault) {
                    if (params.items[*slot - offset].defaults.empty())
                        return fail(arg.at.source, "type.argument-default", "This compile-time parameter has no default.");
                }
                else if (arg.value || text[i]) {
                    supplied[*slot] = original[i];
                    frameOf[*slot] = i;
                }
            }
            // Named arguments can arrive in any order. Resolve their types in
            // declaration order, after binding the preceding type parameters.
            for (std::size_t i = offset; i < supplied.size(); ++i) {
                if (spellings && frameOf[i] != arguments.size()) (*spellings)[i] = sourceSpelling(frameOf[i]);
                if (frameOf[i] != arguments.size() && text[frameOf[i]]) {
                    types[i] = formattedValue(frameOf[i], i);
                    if (types[i].index <= inferred.index) return types[i];
                    continue;
                }
                if (!supplied[i]) continue;
                const auto& parameter = result.table[generic.parameters[i]];
                if (parameter.form == TypeForm::ValueParameter && substitute(generic, parameter.parts.front(), types) == deferred) {
                    // A call can still deduce a preceding type from runtime
                    // arguments. Other declarations only have defaults left.
                    if (pending) {
                        pending->resize(supplied.size());
                        (*pending)[i] = {supplied[i], frames[frameOf[i]]};
                        continue;
                    }
                    for (std::size_t j = offset; j < i; ++j) {
                        if (types[j] != deferred || params.items[j - offset].defaults.empty()) continue;
                        types[j] = defaultArgument(params, generic, types, j, owner, trait);
                        if (types[j] == error) return error;
                    }
                    if (substitute(generic, parameter.parts.front(), types) == deferred)
                        return fail(list.at.source, "type.deduction-missing", "Supply the type of this compile-time argument.");
                }
                types[i] = inExpansion(frames[frameOf[i]], [&] {
                    return comptimeArgument(file, *supplied[i]->value, generic, types, i, owner, trait, supplied[i]->expansion);
                });
                if (types[i] == error || types[i] == deferred) return types[i];
                if (current && patterns && parameter.form == TypeForm::Parameter)
                    (*patterns)[i] = inExpansion(frames[frameOf[i]], [&] { return writtenPattern(file, *supplied[i]->value, types[i]); });
            }
            return {};
        }

        inline ID deduceSignature(
            FileID file,
            ExprID id,
            Expected expected,
            Deduction& call,
            DeductionMode mode,
            std::optional<ID> ownerPattern,
            std::optional<ID> traitOwner,
            std::optional<ID> trait,
            ArgumentFailure* rejected = nullptr,
            ID expectedClosure = deferred,
            SignatureUse use = SignatureUse::Call
        ) {
            auto& [params, generic, types, fixed, pending, inputs, argumentPatterns, spellings] = call;
            const auto& patterns = result.table[generic.signature].parts;
            // A parameter of the callee can be deduced from a concrete argument
            // even in a generic caller. Keep the caller's parameters symbolic.
            const auto contextual = [&](ID pattern, ID actual) -> Expected {
                if (!current || actual.index <= inferred.index) return fixedType(actual);
                auto arguments = types;
                for (std::size_t i = 0; i < arguments.size(); ++i)
                    if (argumentPatterns[i] != deferred) arguments[i] = argumentPatterns[i];
                return {actual, substitute(generic, pattern, arguments)};
            };
            const auto deduce = [&](const DeductionInput& input, ID actual, const std::vector<bool>& locked) -> std::optional<ID> {
                if (actual == error) return error;
                if (result.table[actual].name == "^") return {};
                const auto match = generic.match(result.table, input.pattern, actual, types, locked);
                if (match == GenericFunction::Match::Success) {
                    if (current && input.use != ExpressionUse::Index)
                        generic.match(result.table, input.pattern, expressionPattern(file, input.id), argumentPatterns, locked);
                    return {};
                }
                const auto at = ast(file).exprs[input.id.index].source;
                if (match == GenericFunction::Match::Conflict)
                    return fail(at, "type.deduction-conflict", "The arguments deduce different types for the same type parameter.");
                // A binary operator's other operand is already typed. A shape
                // mismatch rules out this form, leaving the opposite form viable.
                if (use == SignatureUse::OperatorCandidate && input.actual && input.use != ExpressionUse::Index) return deferred;
                return mismatch(at, input.pattern, actual);
            };
            const auto resolveArgument = [&](std::size_t slot) {
                const auto owner = ownerPattern ? substitute(generic, *ownerPattern, types) : deferred;
                const auto bound = concreteType(owner) ? std::optional{owner} : traitOwner;
                if (!pending.empty() && pending[slot].argument) {
                    const auto& argument = pending[slot];
                    return inExpansion(argument.frame, [&] {
                        return comptimeArgument(file, *argument.argument->value, generic, types, slot, bound, trait);
                    });
                }
                return defaultArgument(params, generic, types, slot, bound, trait, spellings.empty() ? nullptr : &spellings[slot]);
            };
            if (expectedClosure != deferred) {
                const auto match = generic.match(result.table, generic.signature, expectedClosure, types, fixed);
                if (match != GenericFunction::Match::Success)
                    return fail(ast(file).exprs[id.index].source,
                        match == GenericFunction::Match::Conflict ? "type.deduction-conflict" : "type.callable-signature",
                        "The expected closure signature does not match this declaration.");
            }
            const auto inInput = [&](const DeductionInput& input, auto action) {
                if (input.expansion) return inExpansion(*input.expansion, action);
                return action();
            };
            const auto explicitTypes = types;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Typed) continue;
                const auto context = substitute(generic, input.pattern, explicitTypes);
                const auto actual = input.actual ? *input.actual : inInput(input, [&] { return expression(file, input.id, contextual(input.pattern, context), true, input.use); });
                if (auto issue = inInput(input, [&] { return deduce(input, actual, fixed); })) return *issue;
                input.actual = actual;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall) continue;
                const auto actual = input.actual ? *input.actual :
                    inInput(input, [&] { return nestedCallType(file, input.id, DeductionMode::Independent); });
                if (actual == deferred) continue;
                if (auto issue = inInput(input, [&] { return deduce(input, actual, fixed); })) return *issue;
                input.actual = actual;
            }
            if (mode == DeductionMode::Independent && std::ranges::find(types, deferred) != types.end()) return deferred;
            if (expected.operandProbe) {
                for (std::size_t i = 0; i < types.size(); ++i) {
                    const auto parameter = generic.parameters[i];
                    if (types[i] == deferred && !fixed[i] && (patterns.front() == parameter || hasTypeArgument(patterns.front(), parameter))) {
                        operandNeedsContext = true;
                        return deferred;
                    }
                }
            }
            auto locked = fixed;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            if (expected.type != inferred && expected.type != deferred) {
                const auto match = generic.match(result.table, result.table.valueType(patterns.front()), expected.type, types, locked, true);
                if (current) generic.match(result.table, result.table.valueType(patterns.front()), expected.pattern, argumentPatterns, locked, true);
                if (match == GenericFunction::Match::Conflict)
                    return fail(ast(file).exprs[id.index].source, "type.deduction-conflict", "The expected return type gives conflicting type arguments.");
            }
            // Explicit auto selects a default even when the call has another source of type information.
            for (std::size_t i = 0; i < types.size(); ++i) {
                if (types[i] != deferred) continue;
                if (!fixed[i]) break;
                types[i] = resolveArgument(i);
                if (types[i] == error) return error;
            }
            const auto contextualTypes = types;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Quoted || substitute(generic, input.pattern, contextualTypes) != deferred) continue;
                const auto actual = inInput(input, [&] { return expression(file, input.id); });
                if (auto issue = inInput(input, [&] { return deduce(input, actual, locked); })) return *issue;
                if (substitute(generic, input.pattern, types) == actual) input.actual = actual;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall || input.actual || substitute(generic, input.pattern, types) != deferred) continue;
                // With no outer context, an inner call may still have a natural string type or a default of its own.
                const auto actual = inInput(input, [&] { return nestedCallType(file, input.id, DeductionMode::WithDefaults); });
                if (actual == deferred) continue;
                if (auto issue = inInput(input, [&] { return deduce(input, actual, locked); })) return *issue;
                input.actual = actual;
            }
            // A dependent runtime argument can still deduce an omitted parameter.
            // Keep the bindings already proved by the other arguments without choosing a default for it.
            if (checkingDefinitions && std::ranges::any_of(inputs, [](const DeductionInput& input) {
                return (input.kind == ArgumentKind::Typed || input.kind == ArgumentKind::GenericCall)
                    && (!input.actual || *input.actual == deferred);
            })) return deferred;
            for (std::size_t i = 0; i < types.size(); ++i) {
                if (types[i] == deferred) types[i] = resolveArgument(i);
                else if (!fixed[i] && result.table[types[i]].form == TypeForm::ValueArgument && !concreteType(types[i])) {
                    // An array may have deduced N before its declared type U.
                    types[i] = substitute(generic, types[i], types);
                    const auto& length = result.table[types[i]];
                    if (length.bits) {
                        const auto type = length.parts.front();
                        if (concreteType(type) && !valueParameterType(type))
                            return fail(ast(file).exprs[id.index].source, "type.comptime-parameter", "This type cannot be used for a compile-time value parameter.");
                        const auto width = TypeTable::width(result.table[type].name);
                        if (width && width < 64 && (*length.bits >> width))
                            return fail(ast(file).exprs[id.index].source, "type.array-length", "The array length does not fit the parameter type.");
                    }
                }
                if (types[i] == error) return error;
                if (
                    types[i] == deferred
                    && (
                        mode != DeductionMode::Final
                        || (
                            validatingDefault()
                            && std::ranges::any_of(inputs, [](const DeductionInput& input) { return input.actual == deferred; })
                        )
                    )
                ) return deferred;
                if (types[i] == deferred) return argumentFailure(ast(file).exprs[id.index].source, {&params.items[i]}, rejected);
            }
            const auto signature = substitute(generic, generic.signature, types);
            if (expectedClosure != deferred && runtimeType(signature) != runtimeType(expectedClosure))
                return fail(ast(file).exprs[id.index].source, "type.callable-signature",
                    "The instantiated signature does not match the expected closure signature.");
            bool valid = true;
            for (const auto& input : inputs) {
                if (input.use == ExpressionUse::Index && input.actual) continue; // Already converted to usize or a range.
                const auto want = substitute(generic, input.pattern, types);
                const auto actual = inInput(input, [&] {
                    return input.actual ? finish(file, input.id, *input.actual, want, true) : expression(file, input.id, contextual(input.pattern, want), true, input.use);
                });
                if (actual == error) valid = false;
            }
            if (valid && current && signature.index > inferred.index && !patterns.empty()) {
                // A qualified operator is the callee here, so its entire signature is needed.
                const auto& syntax = ast(file).exprs[id.index].syntax;
                auto pattern = std::holds_alternative<PathExpr>(syntax) ?
                    contextual(generic.signature, signature).pattern :
                    contextual(patterns.front(), result.table[signature].parts.front()).pattern;
                if (std::holds_alternative<IndexExpr>(syntax) && result.table[pattern].form == TypeForm::Pointer)
                    pattern = elementPattern(pattern);
                local.expressionPatterns[patternSite(file, id.index)] = pattern;
            }
            return valid ? signature : error;
        }

        inline ID packedCallable(const Parameters& params, SourceRange at, Deduction& deduction, ID expected, std::vector<std::size_t>& slots) {
            const auto& generic = deduction.generic;
            auto& table = result.table;
            const auto pattern = table[generic.signature];
            const auto context = table[expected];
            std::vector<ArgumentSlot> available;
            std::vector<std::optional<std::size_t>> packSlots;
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto written = table.valueType(pattern.parts[i + 1]);
                const auto found = std::ranges::find(generic.parameters, written);
                const auto pack = params.items[i].pack;
                std::optional<std::size_t> binding;
                std::optional<std::size_t> length;
                if (pack && found != generic.parameters.end() && packParameters.contains(written)) {
                    binding = static_cast<std::size_t>(found - generic.parameters.begin());
                    const auto& value = table[deduction.types[*binding]];
                    if (value.form == TypeForm::Pack) length = value.parts.size();
                }
                available.push_back({pack, false, length});
                packSlots.push_back(binding);
            }
            if (expected == deferred) {
                for (std::size_t i = 0; i < available.size(); ++i) {
                    const auto& slot = available[i];
                    if (slot.pack && !slot.length)
                        return fail(at, "type.callable-signature", "Supply an expected closure type to determine the runtime pack length.");
                    slots.insert(slots.end(), slot.length.value_or(1), i);
                }
            } else {
                const auto count = context.parts.size() - 1;
                const auto plan = distributePrefix(available, count, std::vector<bool>(count),
                    [&](std::size_t slot, std::size_t parameter, std::size_t element, bool) {
                        if (pattern.transfers[slot] != context.transfers[parameter]) return false;
                        const auto written = table.valueType(pattern.parts[slot + 1]);
                        const auto actual = table.valueType(context.parts[parameter + 1]);
                        if ((table[pattern.parts[slot + 1]].form == TypeForm::Mutable) != (table[context.parts[parameter + 1]].form == TypeForm::Mutable)) return false;
                        if (const auto binding = packSlots[slot]) {
                            const auto& value = table[deduction.types[*binding]];
                            return value.form != TypeForm::Pack || (element < value.parts.size() && table.valueType(value.parts[element]) == actual);
                        }
                        auto trial = deduction.types;
                        return generic.match(table, written, actual, trial, deduction.fixed) == GenericFunction::Match::Success;
                    });
                if (plan.result != ArgumentDistribution::Unique)
                    return fail(at, "type.callable-signature", plan.result == ArgumentDistribution::Ambiguous
                        ? "The closure parameters have more than one distribution among the runtime packs."
                        : "The closure parameters cannot be distributed among the function's parameters.");
                slots = plan.slots;
            }
            auto shape = pattern;
            shape.parts.resize(1);
            shape.transfers.clear();
            std::size_t index = 0;
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto end = std::ranges::upper_bound(slots, i) - slots.begin();
                const auto count = static_cast<std::size_t>(end) - index;
                if (const auto binding = packSlots[i]) {
                    std::vector<ID> elements;
                    if (expected != deferred) {
                        for (std::size_t j = 0; j < count; ++j) elements.push_back(table.valueType(context.parts[index + j + 1]));
                        const auto pack = table.pack(elements);
                        if (deduction.types[*binding] != deferred && deduction.types[*binding] != pack)
                            return fail(at, "type.deduction-conflict", "The closure parameters deduce different elements for the same type pack.");
                        deduction.types[*binding] = pack;
                        deduction.fixed[*binding] = true;
                    } else elements = table[deduction.types[*binding]].parts;
                    const bool writable = table[pattern.parts[i + 1]].form == TypeForm::Mutable;
                    for (auto element : elements) shape.parts.push_back(bindingType(element, writable));
                } else shape.parts.insert(shape.parts.end(), count, pattern.parts[i + 1]);
                shape.transfers.insert(shape.transfers.end(), count, pattern.transfers[i]);
                index += count;
            }
            // A return such as Ts[0] can be resolved once the closure
            // parameters have fixed Ts. Leave other parameters deducible.
            auto known = generic.parameters;
            for (std::size_t i = 0; i < known.size(); ++i)
                if (deduction.types[i] != deferred) known[i] = deduction.types[i];
            shape.parts.front() = substitute(generic, shape.parts.front(), known);
            if (shape.parts.front().index <= inferred.index) return shape.parts.front();
            return table.intern(std::move(shape));
        }

        inline ID genericValue(FileID file, ExprID id, DeclarationRef ref, const FunctionDecl& fn,
            const ComptimeParameterList& params, const GenericFunction& generic, ID expected,
            std::optional<ID> ownerPattern = {}, ID explicitOwner = deferred) {
            if (generic.signature.index <= inferred.index) return generic.signature;
            auto shaped = generic;
            Deduction deduction{params, shaped};
            deduction.spellings.resize(deduction.types.size());
            auto& checked = record(file, id);
            const auto traitOwner = checked.traitOwner;
            const auto trait = checked.trait;
            if (explicitOwner != deferred) {
                if (explicitOwner == error) return error;
                const auto& bound = result.table[explicitOwner].parts;
                if (bound.size() > deduction.types.size()) return deferred;
                std::copy(bound.begin(), bound.end(), deduction.types.begin());
                std::fill_n(deduction.fixed.begin(), bound.size(), true);
            }
            if (const auto* list = typeArguments(file, id)) {
                if (!fn.comptimeParameters) return fail(list->at.source, "type.argument-count", "This member takes no compile-time arguments.");
                if (auto issue = explicitArguments(file, *list, *fn.comptimeParameters, generic, deduction.types, deduction.fixed,
                    explicitOwner == deferred ? traitOwner : std::optional{explicitOwner}, trait,
                    &deduction.pending, &deduction.argumentPatterns, {}, &deduction.spellings)) return *issue;
            }
            const auto at = ast(file).exprs[id.index].source;
            const auto context = expectedClosureType(expected);
            std::vector<std::size_t> slots;
            if (runtimePacks(fn.parameters)) {
                shaped.signature = packedCallable(fn.parameters, at, deduction, context, slots);
                if (shaped.signature.index <= inferred.index) return shaped.signature;
            }
            const auto sig = deduceSignature(file, id, fixedType(deferred), deduction, DeductionMode::Final,
                ownerPattern, traitOwner, trait, nullptr, context);
            if (sig.index <= inferred.index) return sig;
            std::optional<ID> owner;
            if (ownerPattern) owner = runtimeType(substitute(generic, *ownerPattern, deduction.types));
            if (!requirements(params, deduction.types, at, owner ? owner : traitOwner, trait)) return error;
            const auto firstNewInstance = result.instances.size();
            if (traitOwner && trait) {
                if (validatingDefault()) return deferred;
                const auto concrete = runtimeType(*traitOwner);
                const auto* impl = implementation(concrete, runtimeType(*trait));
                if (!impl) return deferred;
                for (auto& argument : deduction.types) argument = runtimeType(argument);
                const auto target = traitMethod(concrete, *impl, ref, at, deduction.types,
                    runtimePacks(fn.parameters) ? runtimeType(sig) : deferred, slots);
                if (!target) return error;
                checked.target = target->declaration;
                checked.instance = target->instance;
            }
            else {
                checked.target = ref;
                checked.instance = functionInstance(at, ref, deduction.types, runtimeType(sig), owner, slots);
            }
            if (!checked.instance) return error;
            if (*checked.instance >= firstNewInstance) result.instances[*checked.instance].callSpelling = deduction.spellings;
            checked.comptimeSpelling = std::move(deduction.spellings);
            return sig;
        }

        inline bool compatibleContextualPattern(FileID file, ExprID expr, ID want) {
            auto& table = result.table;
            const auto& shape = table[want];
            if (want.index <= inferred.index || shape.form == TypeForm::Parameter || shape.form == TypeForm::PackElement
                || shape.form == TypeForm::TraitSelf) return true;
            expr = ungroup(file, expr);
            if (literals(file).matches(expr)) return literals(file).fits(expr, want);
            const auto& syntax = ast(file).exprs[expr.index].syntax;
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) {
                const auto token = interner.text(literal->spelling);
                if (token == "void") return shape.form == TypeForm::Nullable;
                if (literal->tokenKind == TokenKind::String) {
                    if (shape.form != TypeForm::Array && shape.form != TypeForm::Slice
                        && shape.form != TypeForm::Pointer && shape.form != TypeForm::Nullable) return false;
                    if (shape.form == TypeForm::Array && concreteType(shape.parts.front()))
                        return compatibleQuote(token, false, want, false);
                } else if (literal->tokenKind == TokenKind::Character) return false;
            }
            const auto* members = membersOf(want);
            if (const auto* initializer = std::get_if<InitializerExpr>(&syntax)) {
                if (shape.form == TypeForm::Array) {
                    if (initializer->named) return false;
                    if (!shape.length || initializer->hole) return true;
                    if (std::ranges::any_of(initializer->items, [](const InitializerItem& item) { return item.expansion || item.spread; }))
                        return true;
                    if (std::ranges::none_of(initializer->items, [](const InitializerItem& item) { return item.repeat.has_value(); }))
                        return initializer->items.size() == *shape.length;
                    return argumentTrial([&](TypeChecker& trial) {
                        auto remaining = *shape.length;
                        const auto usize = trial.result.table.primitive("usize");
                        for (const auto& item : initializer->items) {
                            std::uint64_t count = 1;
                            if (item.repeat) {
                                if (trial.expression(file, *item.repeat, fixedType(usize)) == error) return error;
                                const auto bits = trial.record(file, *item.repeat).constantBits;
                                if (!bits || !*bits) return error;
                                count = *bits;
                            }
                            if (count > remaining) return error;
                            remaining -= count;
                        }
                        return remaining == 0 ? want : error;
                    });
                }
                if (!members) return false;
                if (members->enumeration) return initializer->named && initializer->items.empty();
                if (!initializer->named) return members->positional;
                return std::ranges::all_of(initializer->items, [&](const InitializerItem& item) {
                    return !item.field || members->names.contains(item.field->symbol);
                });
            }
            const NameExpr* name = std::get_if<NameExpr>(&syntax);
            if (const auto* call = std::get_if<CallExpr>(&syntax))
                name = std::get_if<NameExpr>(&ast(file).exprs[ungroup(file, call->callee).index].syntax);
            if (name && name->name)
                return members && members->enumeration && members->names.contains(name->name->symbol);
            return true;
        }

        inline RuntimeDistribution packCall(
            FileID file, DeclarationRef ref, const FunctionDecl& fn, const NormalizedCall& call,
            Deduction& deduction, DeductionMode mode, bool receiver,
            std::optional<ID> owner, std::optional<ID> trait
        ) {
            RuntimeDistribution result;
            const auto& params = fn.parameters;
            const auto& arguments = call.arguments.items;
            const auto& generic = deduction.generic;
            const auto& pattern = this->result.table[generic.signature];
            auto& table = this->result.table;
            result.slots.resize(arguments.size());
            result.actual.resize(arguments.size());
            std::vector<bool> fixed(params.items.size());
            if (receiver) fixed.front() = true;
            const auto limit = namedSuffix(arguments, params, result.slots, fixed);
            if (!limit) return result;

            const auto count = static_cast<std::size_t>(std::ranges::find_if(arguments, [](const Argument& a) { return a.name.has_value(); }) - arguments.begin());
            const auto first = static_cast<std::size_t>(receiver);
            std::vector<std::optional<std::size_t>> typePacks(params.items.size());
            for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                if (!params.items[slot].pack) continue;
                const auto element = table.valueType(pattern.parts[slot + 1]);
                const auto found = std::ranges::find(generic.parameters, element);
                if (found != generic.parameters.end() && packParameters.contains(element))
                    typePacks[slot] = static_cast<std::size_t>(found - generic.parameters.begin());
            }
            for (std::size_t i = count; i < arguments.size(); ++i) {
                if (arguments[i].useDefault && params.items[result.slots[i]].defaults.empty()) {
                    fail(arguments[i].at.source, "type.argument-default", "This parameter has no default value.");
                    return result;
                }
            }
            // Explicit auto fixes the pack to its defaults before distribution.
            // Leave an unbound pack available as a pattern for runtime deduction.
            const auto offset = deduction.types.size() - deduction.params.items.size();
            for (std::size_t slot = offset; slot < deduction.types.size(); ++slot) {
                if (!deduction.fixed[slot] || deduction.types[slot] != deferred || !deduction.params.items[slot - offset].pack) continue;
                deduction.types[slot] = defaultArgument(deduction.params, generic, deduction.types, slot, owner, trait);
                if (deduction.types[slot] == error) return result;
            }
            std::vector<ArgumentSlot> available;
            for (std::size_t slot = first; slot < *limit; ++slot) {
                const auto& param = params.items[slot];
                std::optional<std::size_t> length;
                if (typePacks[slot]) {
                    const auto& pack = table[deduction.types[*typePacks[slot]]];
                    if (pack.form == TypeForm::Pack) length = pack.parts.size();
                }
                available.push_back({param.pack, !param.defaults.empty(), length});
            }
            std::vector<bool> defaults;
            std::vector<ArgumentKind> kinds(arguments.size(), ArgumentKind::Contextual);
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                defaults.push_back(arg.useDefault);
                if (!arg.value) continue;
                if (auto actual = call.checked(i)) {
                    result.actual[i] = actual;
                    kinds[i] = ArgumentKind::Typed;
                    continue;
                }
                const auto expressionID = *arg.value;
                kinds[i] = argumentKind(file, expressionID);
                if (kinds[i] != ArgumentKind::Typed) continue;
                const auto* prefix = std::get_if<PrefixExpr>(&ast(file).exprs[ungroup(file, expressionID).index].syntax);
                const auto use = prefix && interner.text(prefix->operation) == "~" ? ExpressionUse::Consuming : ExpressionUse::Value;
                result.actual[i] = inExpansion(call.frames[i], [&] { return expression(file, expressionID, fixedType(deferred), false, use); });
                if (*result.actual[i] == error) return result;
            }
            auto known = deduction.types;
            for (std::size_t i = 0; i < known.size(); ++i)
                if (known[i] == deferred) known[i] = generic.parameters[i];
            std::vector<ID> patterns;
            patterns.reserve(params.items.size());
            for (std::size_t slot = 0; slot < params.items.size(); ++slot)
                patterns.push_back(substitute(generic, table.valueType(pattern.parts[slot + 1]), known));
            std::map<std::pair<std::size_t, ID>, bool> compatibility;
            const auto accept = [&](std::size_t slot, std::size_t argument, std::size_t element, bool started) {
                const auto& arg = arguments[argument];
                const auto& param = params.items[slot];
                if (arg.useDefault) return !started && !param.defaults.empty();
                auto want = patterns[slot];
                if (typePacks[slot] && table[want].form == TypeForm::Pack) {
                    const auto& parts = table[want].parts;
                    if (element >= parts.size()) return false;
                    want = table.valueType(parts[element]);
                }
                if (!result.actual[argument]) {
                    if (!arg.value) return false;
                    const auto known = concreteType(want);
                    if (known) {
                        if (const auto compatible = compatibleLiteral(file, *arg.value, want, false)) return *compatible;
                    }
                    const auto [entry, fresh] = compatibility.try_emplace({argument, want});
                    if (!fresh) return entry->second;
                    if (!known && kinds[argument] != ArgumentKind::GenericCall)
                        return entry->second = inExpansion(call.frames[argument], [&] { return compatibleContextualPattern(file, *arg.value, want); });
                    if (!known && table[want].form == TypeForm::Parameter) return entry->second = true;
                    entry->second = argumentTrial([&](TypeChecker& trial) {
                        return trial.inExpansion(call.frames[argument], [&] {
                            if (known) return trial.expression(file, *arg.value, fixedType(want), true,
                                param.transfer ? ExpressionUse::Consuming : ExpressionUse::Value);
                            const auto actual = trial.nestedCallType(file, *arg.value, DeductionMode::Independent);
                            if (actual == error) return error;
                            auto types = deduction.types;
                            return generic.match(trial.result.table, want, actual, types, deduction.fixed) == GenericFunction::Match::Success
                                ? want : error;
                        });
                    });
                    return entry->second;
                }
                const auto actual = *result.actual[argument];
                if (concreteType(want)) return table.accepts(want, actual, true) || table[actual].name == "^";
                if (typePacks[slot]) return true;
                auto inferredTypes = deduction.types;
                return generic.match(table, want, actual, inferredTypes, deduction.fixed) == GenericFunction::Match::Success;
            };
            const auto plan = distributePrefix(available, count, defaults, [&](std::size_t slot, std::size_t arg, std::size_t element, bool started) {
                return accept(slot + first, arg, element, started);
            });
            if (plan.result != ArgumentDistribution::Unique) {
                const auto at = count ? arguments[plan.conflict].at.source : call.arguments.at.source;
                if (plan.result == ArgumentDistribution::None && count && defaults[plan.conflict]
                    && std::ranges::none_of(available, &ArgumentSlot::optional)) {
                    fail(at, "type.argument-default", "This parameter has no default value.");
                    return result;
                }
                fail(at, plan.result == ArgumentDistribution::None ? "type.argument-distribution" : "type.argument-ambiguity",
                    plan.result == ArgumentDistribution::None ? "These arguments cannot be assigned to the parameters."
                    : "These arguments can be assigned to more than one parameter. Use a type suffix, a cast or a named argument.");
                return result;
            }
            std::vector<std::vector<std::size_t>> received(params.items.size());
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                if (i < count) result.slots[i] = plan.slots[i] + first;
                received[result.slots[i]].push_back(i);
            }
            const auto useDefaults = [&](std::size_t slot) {
                const auto& incoming = received[slot];
                return (incoming.empty() || arguments[incoming.front()].useDefault) && !params.items[slot].defaults.empty();
            };
            const auto countOf = [&](std::size_t slot) {
                return useDefaults(slot) ? params.items[slot].defaults.size() : received[slot].size();
            };
            const auto atElement = [&](std::size_t slot, std::size_t element) {
                const auto& incoming = received[slot];
                if (incoming.empty()) return call.arguments.at.source;
                return arguments[incoming[useDefaults(slot) ? 0 : element]].at.source;
            };
            // Only the lengths are shared at first. Accumulate all sources of
            // each element's type before supplying context or taking defaults.
            std::vector<std::optional<std::vector<ID>>> elements(deduction.types.size());
            for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                if (!typePacks[slot]) continue;
                const auto binding = *typePacks[slot];
                auto& types = elements[binding];
                if (!types) {
                    const auto& pack = table[deduction.types[binding]];
                    types = pack.form == TypeForm::Pack ? pack.parts : std::vector<ID>(countOf(slot), deferred);
                }
                if (types->size() != countOf(slot)) {
                    const auto at = countOf(slot) ? atElement(slot, std::min(countOf(slot) - 1, types->size())) : call.arguments.at.source;
                    fail(at, "type.pack-length", "The number of arguments must equal the number of types in the parameter pack.");
                    return result;
                }
            }
            const auto acceptElement = [&](std::size_t slot, std::size_t i, ID actual) {
                if (actual == error) return false;
                if (actual.index <= inferred.index || table[actual].name == "^") return true;
                actual = table.valueType(actual);
                const auto binding = *typePacks[slot];
                auto& element = (*elements[binding])[i];
                if (element == deferred) element = actual;
                if (table.accepts(element, actual, true)) return true;
                const auto at = useDefaults(slot) ? ast(ref.file).exprs[params.items[slot].defaults[i].index].source
                    : ast(file).exprs[arguments[received[slot][i]].value->index].source;
                fail(at, deduction.fixed[binding] ? "type.mismatch" : "type.deduction-conflict",
                    typeMismatch(table.spelling(element), table.spelling(actual)));
                return false;
            };
            const auto defaultElement = [&](ExprID expr, DeductionMode mode) {
                // Defaults are written in the callee's declaration scope.
                FunctionInstance evaluation{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, {}, {}, {}};
                evaluation.owner = owner;
                evaluation.trait = trait;
                auto* caller = std::exchange(current, &evaluation);
                auto callerScope = std::exchange(local, {});
                constantCallers.push_back({caller, currentID, &callerScope});
                for (std::size_t i = offset; i < deduction.types.size(); ++i)
                    bind(deduction.params.items[i - offset].name, fixedType(deduction.types[i]));
                const auto kind = argumentKind(ref.file, expr);
                ID actual = deferred;
                if (kind == ArgumentKind::GenericCall) actual = nestedCallType(ref.file, expr, mode);
                else if (kind == ArgumentKind::Typed || (mode != DeductionMode::Independent && kind == ArgumentKind::Quoted))
                    actual = constantExpression(ref.file, expr, fixedType(deferred), true);
                local = std::move(callerScope);
                current = caller;
                constantCallers.pop_back();
                return actual;
            };
            const auto collect = [&](bool contextual) {
                for (std::size_t slot = first; slot < params.items.size(); ++slot) {
                    if (!typePacks[slot]) continue;
                    const auto binding = *typePacks[slot];
                    for (std::size_t i = 0; i < countOf(slot); ++i) {
                        if (contextual && (*elements[binding])[i] != deferred) continue;
                        const auto nestedMode = contextual ? DeductionMode::WithDefaults : DeductionMode::Independent;
                        if (useDefaults(slot)) {
                            if (!deduction.fixed[binding]
                                && !acceptElement(slot, i, defaultElement(params.items[slot].defaults[i], nestedMode))) return false;
                            continue;
                        }
                        const auto arg = received[slot][i];
                        auto actual = result.actual[arg].value_or(deferred);
                        if (!result.actual[arg]) {
                            const auto expr = *arguments[arg].value;
                            if (kinds[arg] == ArgumentKind::GenericCall)
                                actual = inExpansion(call.frames[arg], [&] { return nestedCallType(file, expr, nestedMode); });
                            else if (contextual && kinds[arg] == ArgumentKind::Quoted)
                                actual = inExpansion(call.frames[arg], [&] { return expression(file, expr); });
                        }
                        if (!acceptElement(slot, i, actual)) return false;
                        if (actual.index > inferred.index) result.actual[arg] = actual;
                    }
                }
                return true;
            };
            if (!collect(false) || (mode != DeductionMode::Independent && !collect(true))) return result;
            for (std::size_t binding = offset; binding < elements.size(); ++binding) {
                auto& types = elements[binding];
                if (!types) continue;
                const auto& param = deduction.params.items[binding - offset];
                if (!deduction.fixed[binding] && !param.defaults.empty()
                    && (types->empty() || std::ranges::find(*types, deferred) != types->end())
                    && mode != DeductionMode::Independent) {
                    const auto fallback = defaultArgument(deduction.params, generic, deduction.types, binding, owner, trait);
                    if (fallback == error) return result;
                    if (table[fallback].form == TypeForm::Pack) {
                        const auto& defaults = table[fallback].parts;
                        if (defaults.size() != types->size()) {
                            fail(call.arguments.at.source, "type.pack-length", "The default type pack length differs from the runtime pack length.");
                            return result;
                        }
                        for (std::size_t i = 0; i < defaults.size(); ++i)
                            if ((*types)[i] == deferred) (*types)[i] = defaults[i];
                    }
                }
                if (const auto missing = std::ranges::find(*types, deferred); missing != types->end()) {
                    if (mode != DeductionMode::Final) result.signature = deferred;
                    else {
                        const auto slot = static_cast<std::size_t>(std::ranges::find(typePacks, std::optional{binding}) - typePacks.begin());
                        fail(atElement(slot, missing - types->begin()), "type.deduction-missing", "The type of this pack element cannot be deduced.");
                    }
                    return result;
                }
                deduction.types[binding] = table.pack(*types);
                deduction.fixed[binding] = true;
            }
            auto shape = pattern;
            shape.parts.resize(1);
            shape.transfers.clear();
            for (std::size_t slot = 0; slot < params.items.size(); ++slot) {
                const auto& param = params.items[slot];
                const auto& incoming = received[slot];
                const auto written = table.valueType(pattern.parts[slot + 1]);
                if (!param.pack && !param.receiver && incoming.empty() && !useDefaults(slot)) {
                    fail(call.arguments.at.source, "type.argument-count", "The call is missing an argument.");
                    return result;
                }
                const auto count = param.pack ? countOf(slot) : 1;
                for (std::size_t i = 0; i < count; ++i) {
                    const auto index = shape.transfers.size();
                    const auto element = typePacks[slot] ? (*elements[*typePacks[slot]])[i] : written;
                    shape.parts.push_back(bindingType(element, table[pattern.parts[slot + 1]].form == TypeForm::Mutable));
                    shape.transfers.push_back(param.transfer);
                    result.parameterSlots.push_back(slot);
                    if (useDefaults(slot)) result.defaults.emplace_back(index, param.defaults[i]);
                    else if (!incoming.empty()) result.slots[incoming[i]] = index;
                }
            }
            result.signature = table.intern(std::move(shape));
            return result;
        }

        inline ID genericCall(
            FileID file,
            ExprID id,
            const CallExpr& call,
            Expected expected,
            DeclarationRef ref,
            const FunctionDecl& fn,
            const ComptimeParameterList& params,
            const GenericFunction& generic,
            DeductionMode mode,
            std::optional<ID> ownerPattern = {},
            ID explicitOwner = deferred,
            std::string_view receiver = {},
            const NormalizedCall* prepared = nullptr
        ) {
            if (generic.signature.index <= inferred.index) return generic.signature;
            const auto callee = ungroup(file, call.callee);
            auto shaped = generic;
            Deduction deduction{params, shaped};
            deduction.spellings.resize(deduction.types.size());
            const auto diagnostics = result.diagnostics.size();
            const auto localArguments = prepared ? std::nullopt : normalizeCall(file, call.arguments);
            const auto* normalized = prepared ? prepared : localArguments ? &*localArguments : nullptr;
            if (!normalized) return result.diagnostics.size() == diagnostics ? deferred : error;
            auto& types = deduction.types;
            if (explicitOwner != deferred) {
                if (explicitOwner == error) return error;
                const auto& bound = result.table[explicitOwner].parts;
                if (bound.size() > types.size()) return deferred;
                std::copy(bound.begin(), bound.end(), types.begin());
                std::fill_n(deduction.fixed.begin(), bound.size(), true);
                if (current) {
                    const auto owner = receiverPattern(file, callee, explicitOwner);
                    const auto& arguments = result.table[owner].parts;
                    if (arguments.size() == bound.size()) std::copy(arguments.begin(), arguments.end(), deduction.argumentPatterns.begin());
                }
            }
            const auto* explicitList = typeArguments(file, callee);
            if (explicitList || !normalized->pieces.empty()) {
                const ComptimeArgumentList empty{call.arguments.at, {}, {}};
                const auto& list = explicitList ? *explicitList : empty;
                if (!fn.comptimeParameters) return fail(list.at.source, "type.argument-count", "This function takes no compile-time arguments.");
                const auto& method = record(file, callee);
                const auto owner = explicitOwner == deferred ? method.traitOwner : std::optional{explicitOwner};
                if (auto issue = explicitArguments(file, list, *fn.comptimeParameters, generic, types, deduction.fixed, owner,
                    method.trait, &deduction.pending, &deduction.argumentPatterns, normalized->pieces, &deduction.spellings)) return *issue;
            }

            RuntimeDistribution distribution;
            const bool packed = runtimePacks(fn.parameters);
            if (packed) {
                const auto& selection = record(file, callee);
                distribution = packCall(file, ref, fn, *normalized, deduction, mode, !receiver.empty(),
                    explicitOwner == deferred ? selection.traitOwner : std::optional{explicitOwner}, selection.trait);
                if (distribution.signature.index <= inferred.index) return distribution.signature;
                shaped.signature = distribution.signature;
            }
            else {
                if (!distribute(normalized->arguments, &fn.parameters, fn.parameters.items.size(), distribution.slots, !receiver.empty())) return error;
                distribution.actual.resize(distribution.slots.size());
            }
            auto& checkedCall = record(file, id);
            checkedCall.arguments.emplace();
            checkedCall.argumentSlots = distribution.slots;
            checkedCall.parameterSlots = distribution.parameterSlots;
            checkedCall.runtimeDefaults.clear();
            for (const auto& [slot, value] : distribution.defaults) checkedCall.runtimeDefaults.emplace(slot, value);
            const auto& patterns = result.table[shaped.signature].parts;
            for (std::size_t i = 0; i < distribution.slots.size(); ++i) {
                const auto& arg = normalized->arguments.items[i];
                if (!arg.value) continue;
                const auto slot = distribution.slots[i];
                const auto actual = normalized->checked(i);
                checkedCall.arguments->push_back({*arg.value, arg.at.source, slot, normalized->frames[i].path});
                deduction.inputs.push_back({
                    *arg.value,
                    result.table.valueType(patterns[slot + 1]),
                    actual ? ArgumentKind::Typed : argumentKind(file, *arg.value),
                    packed ? (result.table[shaped.signature].transfers[slot] ? ExpressionUse::Consuming : ExpressionUse::Value)
                        : parameterUse(&fn, slot, result.table[shaped.signature]),
                    actual ? actual : distribution.actual[i], &normalized->frames[i]
                });
            }
            const auto& selection = record(file, callee);
            const auto signature = deduceSignature(file, id, expected, deduction, mode, ownerPattern, selection.traitOwner, selection.trait);
            if (checkingDefinitions && signature != error) record(file, callee).symbolicArguments = types;
            if (signature.index <= inferred.index) {
                recordGroupedCallee(file, call.callee, callee);
                return signature;
            }
            std::optional<ID> owner;
            if (ownerPattern) owner = substitute(generic, *ownerPattern, types);
            const auto source = ast(file).exprs[id.index].source;
            if (current && current->defaultMethod) {
                if (!requirements(params, types, source, owner ? owner : selection.traitOwner, selection.trait)) return error;
                if (validatingDefault()) return result.table[signature].parts.front();
                for (auto& argument : types) argument = runtimeType(argument);
                if (owner) owner = runtimeType(*owner);
            }
            if (!requirements(params, types, source, owner ? owner : selection.traitOwner, selection.trait)) return error;
            if (selection.builtin == "dispatch-pack" && selection.trait) {
                const auto trait = runtimeType(*selection.trait);
                const auto slot = packedDispatchSlot(trait, ref, runtimeType(signature), distribution.parameterSlots, source);
                auto& target = record(file, callee);
                target.type = signature;
                target.category = ValueCategory::Prvalue;
                target.dispatchSlot = slot;
                auto& checked = record(file, id);
                checked.target = ref;
                checked.receiver = receiver;
                checked.builtin = "dispatch";
                checked.dispatchSlot = slot;
                recordGroupedCallee(file, call.callee, callee);
                return result.table[signature].parts.front();
            }
            std::optional<std::size_t> instance;
            const auto firstNewInstance = result.instances.size();
            const auto traitReceiver = selection.traitReceiver;
            TypedExpression calleeInfo{signature};
            if (checkingDefinitions) calleeInfo.symbolicArguments = types;
            if (selection.traitOwner && selection.trait) {
                const auto concrete = runtimeType(*selection.traitOwner);
                const auto* impl = implementation(concrete, runtimeType(*selection.trait));
                if (!impl) return deferred;
                if (!requirements(params, types, source, concrete, impl->identity)) return error;
                calleeInfo.traitDeclaration = ref;
                if (!packed && traitSignature(ref, concrete, impl->identity, types, &calleeInfo) == error) return error;
                const auto method = traitMethod(concrete, *impl, ref, source, types,
                    packed ? runtimeType(signature) : deferred, distribution.parameterSlots);
                if (!method) return error;
                instance = method->instance;
                ref = method->declaration;
            }
            else instance = functionInstance(source, ref, types, runtimeType(signature), owner, distribution.parameterSlots);
            if (!instance) return error;
            calleeInfo.instance = instance;
            if (*instance >= firstNewInstance) result.instances[*instance].callSpelling = deduction.spellings;
            calleeInfo.comptimeSpelling = std::move(deduction.spellings);
            calleeInfo.target = ref;
            calleeInfo.receiver = receiver;
            calleeInfo.traitReceiver = traitReceiver;
            calleeInfo.category = ValueCategory::Prvalue;
            record(file, callee) = std::move(calleeInfo);
            recordGroupedCallee(file, call.callee, callee);
            record(file, id).receiver = receiver;
            record(file, id).target = ref;
            record(file, id).instance = instance;
            return result.table[signature].parts.front();
        }

        inline ID cArgument(FileID file, ExprID id, ID expected, bool variadic) {
            const auto& node = ast(file).exprs[id.index];
            ID actual;
            if (index.files.at(file)->hasError(node.source)) actual = error;
            else if (auto* group = std::get_if<GroupExpr>(&node.syntax)) {
                actual = cArgument(file, group->expression, expected, variadic);
                record(file, id).constantBits = record(file, group->expression).constantBits;
            }
            else if (const auto* prefix = std::get_if<PrefixExpr>(&node.syntax); prefix && interner.text(prefix->operation) == "dup")
                actual = cArgument(file, prefix->operand, expected, variadic);
            else if (variadic && literals(file).matches(id)) actual = literals(file).variadicNumber(id);
            else actual = result.table.valueType(infer(file, id, fixedType(expected), ExpressionUse::Consuming));
            if (actual != error && childDiverges(file, node.syntax)) actual = result.table.primitive("^");
            finish(file, id, actual, deferred, true);
            record(file, id).expected = expected;
            return actual;
        }

        inline ID cCall(FileID file, ExprID id, const NormalizedCall& call, DeclarationRef ref, const SemanticType& signature) {
            const auto& arguments = call.arguments.items;
            const auto count = signature.parts.size() - 1;
            const auto& at = index.cImports.origins.at({ref.file, ref.declaration.index});
            const auto problem = [&](SourceRange site, std::string code, std::string message) {
                return fail(site, std::move(code), std::move(message), {}, {{at, "C declaration"}});
            };
            if (arguments.size() < count || (!index.cImports.external(ref)->variadic && arguments.size() != count))
                return problem(call.arguments.at.source, "type.argument-count", "Wrong number of arguments for this C function.");
            auto& checked = record(file, id);
            checked.arguments.emplace();
            bool valid = true;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& arg = arguments[i];
                if (arg.name || arg.useDefault || !arg.value)
                    return problem(arg.at.source, "type.c-argument", "A C function requires explicit positional arguments.");
                const auto expr = *arg.value;
                const auto want = i < count ? signature.parts[i + 1] : deferred;
                const auto firstDiagnostic = result.diagnostics.size();
                checked.arguments->push_back({expr, arg.at.source, i, call.frames[i].path});
                const auto actual = inExpansion(call.frames[i], [&] { return cArgument(file, expr, want, i >= count); });
                if (actual == error) {
                    const auto site = ast(file).exprs[expr.index].source;
                    for (auto n = firstDiagnostic; n < result.diagnostics.size(); ++n) {
                        auto& diagnostic = result.diagnostics[n];
                        const auto range = diagnostic.range;
                        if (range.file != site.file || range.begin < site.begin || range.end > site.end) continue;
                        if (!std::ranges::any_of(diagnostic.related, [](const auto& related) { return std::holds_alternative<CLocation>(related.location); }))
                            diagnostic.related.push_back({at, "C declaration"});
                    }
                    valid = false;
                    continue;
                }
                if (actual == deferred || result.table[actual].name == "^") continue;
                auto outer = [&](ID t) -> const SemanticType& {
                    return result.table[result.table[t].form == TypeForm::Nullable ? result.table[t].parts.front() : t];
                };
                if (i < count) {
                    if (!result.table.sameCType(actual, want)) {
                        problem(arg.at.source, "type.c-argument", typeMismatch(result.table.spelling(want), result.table.spelling(actual), "Argument type mismatch."));
                        valid = false;
                    }
                    else if (outer(want).form == TypeForm::Pointer && result.table[outer(want).parts.front()].form == TypeForm::Mutable && result.table[outer(actual).parts.front()].form != TypeForm::Mutable) {
                        problem(arg.at.source, "type.c-pointee", "This C parameter requires a pointer to a mutable object.");
                        valid = false;
                    }
                }
                else {
                    const auto& shape = result.table[actual];
                    if (!cCompatible(actual) || (shape.form == TypeForm::Primitive && shape.name != "f64" && (shape.name == "f32" || TypeTable::width(shape.name) < 32))) {
                        problem(arg.at.source, "type.c-variadic-argument", "A variadic C argument must already have its promoted C type.");
                        valid = false;
                    }
                }
            }
            return valid ? signature.parts.front() : error;
        }

        inline ID operatorValue(FileID file, ExprID id, const PathExpr& path, ID expected) {
            const auto& operation = *path.segment.operation;
            const auto name = interner.text(*operation.spelling);
            const auto at = operation.at.source;
            auto owner = pathOwner(file, id, path);
            if (isTraitPath(file, path, owner)) {
                const auto trait = pathTrait(file, path, owner, at);
                if (trait.index <= inferred.index) return trait;
                const auto& operators = traits.at(*result.table[trait].declaration).operators;
                for (auto ref : operators) if (operatorDecl(ref).operation.spelling == operation.spelling) {
                    record(file, id).target = ref;
                    record(file, id).traitDeclaration = ref;
                    return uncalledTraitPath(at);
                }
                return fail(at, "type.qualified-operator", "This trait has no operator with the requested name.");
            }
            if (owner.index <= inferred.index) return owner;
            std::optional<ID> trait;
            if (const auto& query = result.table[owner]; query.form == TypeForm::TraitImplementation) {
                owner = query.parts.front();
                trait = query.parts[1];
            }
            if (!concreteType(owner)) return deferred;
            const auto want = expectedClosureType(expected);
            OperatorMatch selected{};
            ID selectedSignature = deferred;
            for (std::size_t arity = 1; arity <= 2; ++arity) {
                if (want != deferred && result.table[want].parts.size() != arity + 1) continue;
                for (std::size_t receiver = 0; receiver < arity; ++receiver) {
                    auto match = trait ? lookupOperator(at, owner, name, arity, receiver, trait)
                        : OperatorMatch{ownOperator(owner, name, arity, receiver)};
                    if (!match.ref) continue;
                    if (want != deferred && result.table.valueType(result.table[want].parts[receiver + 1]) != owner) continue;
                    const auto& op = operatorDecl(*match.ref);
                    if (!op.comptimeParameters && want != deferred) {
                        const auto signature = operatorSignature(*match.ref, owner);
                        if (signature.index > inferred.index && runtimeType(signature) != runtimeType(want)) continue;
                    }
                    const auto signature = selectOperator(file, id, match, owner, receiver, {}, deferred, nullptr,
                        path.segment.arguments ? &*path.segment.arguments : nullptr, want);
                    if (signature == error) return error;
                    if (signature == deferred) continue;
                    if (selected.ref && selected.ref != match.ref)
                        return fail(at, "type.qualified-operator", "This path can name more than one operator form.");
                    selected = match;
                    selectedSignature = signature;
                }
            }
            if (!selected.ref)
                return fail(at, "type.qualified-operator", "This path has no operator with the requested signature.");
            auto& checked = record(file, id);
            checked.target = selected.ref;
            checked.instance = selected.instance;
            if (auto found = result.operatorInstances.find({selected.ref->file, selected.ref->declaration.index, owner});
                !checked.instance && found != result.operatorInstances.end()) checked.instance = found->second;
            return selectedSignature;
        }

        inline ID traitPathReceiver(FileID file, NormalizedCall& call, std::size_t slot, ExpressionUse use, ID trait) {
            const auto& arg = call.arguments.items[slot];
            if (!arg.value) return fail(arg.at.source, "type.argument-count", "Supply an argument for the receiver.");
            const auto id = *arg.value;
            // Only a bare initializer or null value gets the receiver-specific diagnostic.
            const bool needsType = requiresOperandType(file, id);
            const auto cached = call.checked(slot);
            const auto actual = cached ? *cached : inExpansion(call.frames[slot], [&] {
                return expression(file, id, needsType ? unboundOperand() : fixedType(deferred), false, use);
            });
            call.remember(slot, actual);
            if (actual == deferred && needsType)
                return fail(arg.at.source, "type.argument-type", "The receiver has no expected type. Write its type explicitly.");
            const auto owner = result.table.valueType(actual);
            if (!concreteType(owner) || !concreteType(trait)) return actual == error ? error : deferred;
            return owner;
        }

        inline ID missingTraitReceiver(SourceRange at, ID owner, ID trait) {
            const auto& shape = result.table[owner];
            const bool pointeeImplements = shape.form == TypeForm::Pointer && satisfies(runtimeType(shape.parts.front()), runtimeType(trait));
            return fail(at, "type.trait-missing",
                diagnosticCode(result.table.spelling(owner)) + " does not implement " + diagnosticCode(result.table.spelling(trait)) + ".",
                pointeeImplements ? "Dereference the pointer explicitly, as in `*p`." : "");
        }

        inline ID namedTraitCall(FileID file, ExprID callee, const PathExpr& path, ID trait, const Arguments& args,
            std::optional<NormalizedCall>& normalized) {
            const auto& name = *path.segment.name;
            const auto at = name.at.source;
            trait = pathTrait(file, path, trait, at);
            if (trait.index <= inferred.index) return trait;
            auto& checked = record(file, callee);
            if (traitMember(checked, name, deferred, trait, false) == error) return error;
            const auto& fn = std::get<FunctionDecl>(syntaxOf(*checked.traitDeclaration));
            if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                return fail(at, "type.trait-path", "This method has no receiver. Call a static method as `(Trait in Type):method()`.");
            if (path.segment.arguments && !fn.comptimeParameters)
                return fail(path.segment.arguments->at.source, "type.argument-count", "This function has no compile-time parameters.");
            const auto before = result.diagnostics.size();
            normalized = normalizeCall(file, args);
            if (!normalized) return before == result.diagnostics.size() ? deferred : error;
            const auto& items = normalized->arguments.items;
            const auto firstNamed = std::ranges::find_if(items, [](const auto& arg) { return arg.name.has_value(); });
            const auto misplaced = std::find_if(firstNamed, items.end(), [](const auto& arg) { return !arg.name; });
            if (misplaced != items.end())
                return fail(misplaced->at.source, "type.argument-style", "A positional argument cannot follow a named argument.");
            if (firstNamed == items.begin())
                return fail(args.at.source, "type.argument-count", "The call is missing an argument for the receiver.");
            const auto owner = traitPathReceiver(file, *normalized, 0, parameterUse(&fn, 0, fn.parameters.items.front().transfer), trait);
            if (owner.index <= inferred.index) return owner;
            if (!satisfies(runtimeType(owner), runtimeType(trait)))
                return missingTraitReceiver(normalized->arguments.items.front().at.source, owner, trait);
            return finish(file, callee, traitMember(checked, name, owner, trait, false), deferred, false);
        }

        inline ID qualifiedOperatorForm(FileID file, ExprID callee, const PathExpr& path, NormalizedCall& call, std::size_t receiver,
            ID owner, std::optional<ID> trait, bool direct, OperatorMatch match, std::optional<DeclarationRef> requirement,
            QualifiedOperatorTrial* trial = nullptr) {
            const auto& args = call.arguments;
            const auto& self = args.items[receiver];
            const auto* explicitArgs = path.segment.arguments ? &*path.segment.arguments : nullptr;
            const auto name = interner.text(*path.segment.operation->spelling);
            const auto at = ast(file).exprs[callee.index].source;
            const auto& param = operatorDecl(direct ? *requirement : *match.ref).parameters.items[receiver];
            const auto use = parameterUse(nullptr, receiver, param.transfer);
            if (direct) {
                record(file, callee).target = requirement;
                record(file, callee).traitDeclaration = requirement;
                owner = traitPathReceiver(file, call, receiver, use, *trait);
                if (trial) trial->operandError = call.checked(receiver) == error;
                if (owner.index <= inferred.index) return owner;
                if (!satisfies(runtimeType(owner), runtimeType(*trait))) return missingTraitReceiver(self.at.source, owner, *trait);
                if (trial) trial->receiverMatches = true;
                match = lookupOperator(at, owner, name, args.items.size(), receiver, trait);
                if (!match.ref) return fail(at, "type.qualified-operator", "This trait implementation has no matching operator form.");
            }
            else if (self.value) {
                const auto actual = inExpansion(call.frames[receiver], [&] {
                    return checkOperatorOperand(file, *self.value, call.checked(receiver), owner, use);
                });
                if (actual == error) return error;
                call.remember(receiver, actual);
                if (trial) trial->receiverMatches = true;
            }
            if (!requirement && trait && explicitArgs) requirement = match.ref;

            const auto other = receiver ? 0u : 1u;
            const auto operand = args.items.size() == 2 ? args.items[other].value : std::nullopt;
            const bool generic = operatorDecl(*match.ref).comptimeParameters.has_value();
            const auto sig = selectOperator(file, callee, match, owner, receiver, operand, call.checked(other).value_or(deferred),
                nullptr, explicitArgs, deferred, nullptr, operand ? &call.frames[other] : nullptr);
            if (sig.index <= inferred.index) return sig;
            if (operand) {
                const auto actual = inExpansion(call.frames[other], [&] {
                    if (generic) return record(file, *operand).type;
                    const auto& signature = result.table[sig];
                    return checkOperatorOperand(file, *operand, call.checked(other), signature.parts[other + 1],
                        parameterUse(nullptr, other, signature));
                });
                if (actual == error) return error;
                call.remember(other, actual);
            }

            auto& checked = record(file, callee);
            checked.target = match.ref;
            checked.traitDeclaration = requirement;
            if (direct) checked.trait = trait;
            checked.instance = match.instance;
            if (const auto instance = result.operatorInstances.find({match.ref->file, match.ref->declaration.index, owner});
                !checked.instance && instance != result.operatorInstances.end()) checked.instance = instance->second;
            return finish(file, callee, sig, deferred, false);
        }

        inline ID qualifiedOperator(FileID file, ExprID callee, const PathExpr& path, NormalizedCall& call) {
            const auto& args = call.arguments;
            const auto& operation = *path.segment.operation;
            const auto name = interner.text(*operation.spelling);
            const auto at = ast(file).exprs[callee.index].source;
            auto owner = pathOwner(file, callee, path);
            const bool direct = isTraitPath(file, path, owner);
            std::optional<ID> trait;
            if (direct) {
                trait = pathTrait(file, path, owner, operation.at.source);
                if (trait->index <= inferred.index) return *trait;
            }
            else {
                if (owner.index <= inferred.index) return owner;
                if (const auto& query = result.table[owner]; query.form == TypeForm::TraitImplementation) {
                    owner = query.parts.front();
                    trait = query.parts[1];
                }
            }
            if (!trait && name == "if" && args.items.size() == 1 && (result.table[owner].name == "bool" || result.table[owner].form == TypeForm::Nullable)) {
                if (path.segment.arguments) return fail(path.segment.arguments->at.source, "type.argument-count", "This operator has no compile-time parameters.");
                record(file, callee).builtin = "condition";
                return finish(file, callee, callableType({TypeForm::Closure, {}, {result.table.primitive("bool"), owner}, {false}}), deferred, false);
            }
            OperatorMatch matches[2]{};
            std::optional<DeclarationRef> requirements[2]{};
            std::vector<std::size_t> forms;
            for (std::size_t receiver = 0; receiver < std::min<std::size_t>(args.items.size(), 2); ++receiver) {
                if (direct) {
                    const auto& operators = traits.at(*result.table[*trait].declaration).operators;
                    requirements[receiver] = findOperator(operators, name, args.items.size(), receiver);
                    if (requirements[receiver]) forms.push_back(receiver);
                } else {
                    matches[receiver] = trait ? lookupOperator(at, owner, name, args.items.size(), receiver, trait)
                        : OperatorMatch{ownOperator(owner, name, args.items.size(), receiver)};
                    if (matches[receiver].ref) forms.push_back(receiver);
                }
            }
            const auto apply = [&](TypeChecker& checker, NormalizedCall& prepared, std::size_t slot, QualifiedOperatorTrial* trial = nullptr) {
                return checker.qualifiedOperatorForm(file, callee, path, prepared, slot, owner, trait, direct,
                    matches[slot], requirements[slot], trial);
            };
            if (forms.size() == 1) return apply(*this, call, forms.front());
            if (forms.size() == 2) {
                const OperatorOperandScope reuse{*this, args.at.source};
                for (std::size_t i = 0; i < 2; ++i) {
                    if (const auto expr = args.items[i].value) {
                        const auto actual = inExpansion(call.frames[i], [&] { return probeOperand(file, *expr); });
                        if (actual == error) return error;
                        if (actual) call.remember(i, *actual);
                    }
                }
                const auto attempt = [&](std::size_t slot) {
                    return checkingTrial([&](TypeChecker& checker) {
                        auto prepared = call;
                        QualifiedOperatorTrial outcome;
                        const auto sig = apply(checker, prepared, slot, &outcome);
                        const auto& diagnostics = checker.result.diagnostics;
                        const auto issue = std::ranges::find(diagnostics, DiagnosticSeverity::Error, &Diagnostic::severity);
                        const auto unknown = std::ranges::find_if(diagnostics, [&](const Diagnostic& diagnostic) {
                            if (diagnostic.code != "type.unknown-name") return false;
                            return std::ranges::any_of(args.items, [&](const Argument& arg) {
                                const auto range = arg.at.source;
                                return range.file == diagnostic.range.file && range.begin <= diagnostic.range.begin && diagnostic.range.end <= range.end;
                            });
                        });
                        outcome.operandError |= unknown != diagnostics.end();
                        outcome.viable = sig.index > inferred.index && issue == diagnostics.end();
                        outcome.failure = sig == error ? error : deferred;
                        if (unknown != diagnostics.end()) outcome.diagnostic = *unknown;
                        else if (issue != diagnostics.end()) outcome.diagnostic = *issue;
                        return outcome;
                    });
                };
                auto left = attempt(0);
                if (left.viable) return apply(*this, call, 0);
                auto right = attempt(1);
                if (right.viable) return apply(*this, call, 1);
                const bool preferRight = !left.operandError && (right.operandError || (!left.receiverMatches && right.receiverMatches));
                auto& failure = preferRight ? right : left;
                return failure.diagnostic ? fail(std::move(*failure.diagnostic)) : failure.failure;
            }
            if (trait) return fail(at, "type.qualified-operator", "This trait implementation has no matching operator form.");
            if (const auto* members = membersOf(owner)) {
                if (std::ranges::any_of(members->operators, [&](auto ref) { return operatorDecl(ref).operation.spelling == operation.spelling; }))
                    return fail(at, "type.qualified-operator", "This type has no matching operator form.");
                if (!members->completeBody) return deferred;
            }
            if (!concreteType(owner)) return deferred;
            return fail(operation.at.source, "resolve.type-member", "The type has no operator named " + diagnosticCode(FunctionInstance::operatorSpelling(name)) + ".");
        }

        inline ID genericMember(
            FileID file,
            ExprID id,
            const CallExpr* call,
            Expected expected,
            DeclarationRef ref,
            const FunctionDecl& fn,
            Site site,
            ID explicitOwner,
            DeductionMode mode,
            std::string_view receiver = {}
        ) {
            if (genericDeclaration(explicitOwner)) explicitOwner = deferred;
            const auto& node = ast(site.first).decls[site.second].syntax;
            const auto* rec = std::get_if<TypeDecl>(&node);
            const auto& name = rec ? rec->name : std::get<EnumDecl>(node).name;
            if (!name) return deferred;
            const auto& ownerList = rec ? rec->parameters : std::get<EnumDecl>(node).parameters;
            auto owner = nominal({site.first, DeclID{site.second}}, *name);
            GenericFunction pattern;
            ComptimeParameterList params{};
            if (ownerList) {
                const auto found = typeParameters.find(site);
                if (found == typeParameters.end()) return deferred;
                params = *ownerList;
                pattern = found->second;
                auto shape = result.table[owner];
                shape.parts = pattern.parameters;
                owner = result.table.intern(std::move(shape));
            }
            if (fn.comptimeParameters) {
                const auto own = generics.find({ref.file, ref.declaration.index});
                if (own == generics.end()) return deferred;
                params.items.insert(params.items.end(), fn.comptimeParameters->items.begin(), fn.comptimeParameters->items.end());
                pattern.parameters.insert(pattern.parameters.end(), own->second.parameters.begin(), own->second.parameters.end());
            }
            auto* caller = std::exchange(current, nullptr);
            pattern.signature = signature(ref.file, fn.result, fn.parameters, TypeForm::Closure, owner);
            current = caller;
            if (!call) return genericValue(file, id, ref, fn, params, pattern, expected.type, owner, explicitOwner);
            return genericCall(file, id, *call, expected, ref, fn, params, pattern, mode, owner, explicitOwner, receiver);
        }

        inline ID floatBitCall(FileID file, ExprID id, const NormalizedCall& call, const TypedExpression& callee,
            const MemberExpr* member) {
            const auto& types = result.table[callee.type].parts;
            auto& checked = record(file, id);
            const auto& args = call.arguments;
            if (!call.pieces.empty() || args.items.size() != (member ? 0 : 1))
                return fail(args.at.source, "type.argument-count", member ? "`toBits` takes no arguments after its receiver." : "This bit conversion takes one argument.");
            if (member) {
                if (!member->dereference) {
                    const auto& receiver = record(file, member->operand);
                    checked.constantBits = receiver.constantBits;
                    checked.unevaluatedConstant = receiver.unevaluatedConstant;
                }
            }
            else {
                const auto& arg = args.items.front();
                const auto name = callee.builtin == "fromBits" ? "bits" : "self";
                if (arg.name && interner.text(arg.name->symbol) != name)
                    return fail(arg.name->at.source, "type.argument-name", "Unknown parameter " + diagnosticCode(interner.text(arg.name->symbol)) + ".");
                if (!arg.value) return fail(arg.at.source, "type.argument-count", "This parameter has no default argument.");
                if (inExpansion(call.frames.front(), [&] {
                    const auto actual = expression(file, *arg.value, fixedType(types[1]), true);
                    const auto& operand = record(file, *arg.value);
                    checked.constantBits = operand.constantBits;
                    checked.unevaluatedConstant = operand.unevaluatedConstant;
                    return actual;
                }) == error) return error;
                checked.arguments = std::vector<TypedArgument>{{*arg.value, arg.at.source, 0, call.frames.front().path}};
            }
            checked.builtin = callee.builtin;
            return types.front();
        }

        inline ID callType(FileID file, ExprID id, const CallExpr& call, Expected expected, DeductionMode mode = DeductionMode::Final) {
            if (pathBase && pathBase->file == file) {
                const auto at = ast(file).exprs[id.index].source;
                if (pathBase->begin <= at.begin && at.end <= pathBase->end && pathWarnings.emplace(file, pathBase->begin).second)
                    result.diagnostics.push_back({"type.unevaluated-path", "A path uses only the static type. This call is never evaluated.", at, {}, DiagnosticSeverity::Warning});
            }
            const auto calleeID = ungroup(file, call.callee);
            const auto* entry = use(file, calleeID);
            if (
                const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax);
                path
                && path->segment.name
                && interner.text(path->segment.name->symbol) == "tag_of"
            ) {
                if (const auto base = reflectionBase(file, path->base, "enum")) {
                    const auto owner = reflectionType(file, *base);
                    if (!concreteType(owner)) return deferred;
                    const auto* members = membersOf(owner);
                    if (!members || !members->enumeration) return fail(path->segment.name->at.source, "type.enum-reflection", "`tag_of` requires a tagged enum.");
                    if (!result.enums.contains(owner)) for (auto ref : members->blocks)
                        checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), owner);
                    if (!result.enums.contains(owner)) return deferred;
                    const auto& layout = result.enums.at(owner);
                    if (result.table[layout.tag].name == "void") return fail(path->segment.name->at.source, "type.enum-reflection", "This enum has no tag.");
                    if (call.arguments.items.size() != 1 || !call.arguments.items.front().value)
                        return fail(call.arguments.at.source, "type.argument-count", "`tag_of` takes one enum value.");
                    const auto arg = *call.arguments.items.front().value;
                    if (expression(file, arg, {owner, writtenPattern(file, *base, owner)}, true) == error) return error;
                    const auto& value = result.table[knownValue(file, arg, owner)];
                    if (value.variant) for (const auto& [ref, tag] : layout.discriminants)
                        if (*value.variant == Key{ref.file, ref.declaration.index, ref.declarator}) record(file, id).constantBits = tag;
                    record(file, id).builtin = "enum-tag";
                    return layout.tag;
                }
            }
            if (
                const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax);
                path
                && path->segment.name
                && interner.text(path->segment.name->symbol) == "wrapping"
            ) {
                const auto* base = std::get_if<ExprID>(&path->base);
                const auto* name = base ? std::get_if<NameExpr>(&ast(file).exprs[base->index].syntax) : nullptr;
                if (name && name->compiler && name->name && interner.text(name->name->symbol) == "#arith") {
                    if (call.arguments.items.size() != 1 || !call.arguments.items.front().value)
                        return fail(call.arguments.at.source, "type.argument-count", "`Wrapping` takes one expression.");
                    const auto saved = std::exchange(wrapping, true);
                    const auto expr = *call.arguments.items.front().value;
                    auto value = expression(file, expr, expected);
                    wrapping = saved;
                    record(file, id).constantBits = record(file, expr).constantBits;
                    record(file, id).builtin = "wrapping";
                    return value;
                }
            }
            if (const auto constructed = variant(file, calleeID, expected, &call.arguments, mode != DeductionMode::Independent)) {
                auto& callee = record(file, calleeID);
                callee.category = ValueCategory::Prvalue;
                callee.type = *constructed;
                callee.expected = expected.type;
                recordGroupedCallee(file, call.callee, calleeID);
                record(file, id).target = callee.target;
                record(file, id).constantValue = callee.constantValue;
                if (current) local.expressionPatterns[patternSite(file, id.index)] = expressionPattern(file, calleeID);
                return *constructed;
            }
            const FunctionDecl* function = nullptr;
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                if (const auto* fn = std::get_if<FunctionDecl>(&decl)) {
                    if (!fn->parameters.errors.empty()) return error;
                    const auto generic = generics.find({ref->file, ref->declaration.index});
                    if (generic != generics.end() && !owners.contains({ref->file, ref->declaration.index})) return genericCall(file, id, call, expected, *ref, *fn, comptimeParameters(*fn), generic->second, mode);
                    if (auto it = owners.find({ref->file, ref->declaration.index}); it != owners.end() && (fn->comptimeParameters || runtimePacks(fn->parameters) || typeParameters.contains(it->second))) {
                        const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax);
                        if (!path) return deferred;
                        if (entry->name && !memberVisible(index.members.at(it->second), *entry->name, entry->range))
                            return fail(entry->range, "type.private-field", "This member is private here.");
                        return genericMember(file, id, &call, expected, *ref, *fn, it->second, pathOwner(file, calleeID, *path), mode);
                    }
                    if (!fn->comptimeParameters && typeArguments(file, calleeID))
                        return fail(ast(file).exprs[calleeID.index].source, "type.argument-count", "This function has no compile-time parameters.");
                    function = fn;
                }
            }
            const auto& syntax = ast(file).exprs[calleeID.index].syntax;
            const auto* path = std::get_if<PathExpr>(&syntax);
            std::optional<NormalizedCall> normalized;
            ID callee;
            if (path && path->segment.operation && path->segment.operation->spelling) {
                const auto before = result.diagnostics.size();
                normalized = normalizeCall(file, call.arguments);
                if (!normalized) return before == result.diagnostics.size() ? deferred : error;
                callee = qualifiedOperator(file, calleeID, *path, *normalized);
                recordGroupedCallee(file, call.callee, calleeID);
            }
            else if (path && path->segment.name && entry && entry->target.kind == "type-dependent"
                && isTraitPath(file, *path, pathOwner(file, calleeID, *path))) {
                callee = namedTraitCall(file, calleeID, *path, pathOwner(file, calleeID, *path), call.arguments, normalized);
                recordGroupedCallee(file, call.callee, calleeID);
            }
            else callee = expression(file, call.callee, fixedType(deferred), false, ExpressionUse::Callee);
            if (path && path->segment.name && !identity(entry) && record(file, calleeID).target && !record(file, calleeID).trait) {
                const auto ref = *record(file, calleeID).target;
                const auto* fn = std::get_if<FunctionDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                if (fn && (fn->comptimeParameters || runtimePacks(fn->parameters))) {
                    const auto owner = pathOwner(file, calleeID, *path);
                    if (const auto site = result.table[owner].declaration)
                        return genericMember(file, id, &call, expected, ref, *fn, *site, owner, mode);
                }
            }
            if (callee == deferred) {
                const auto& selected = record(file, calleeID);
                const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[calleeID.index].syntax);
                if (selected.traitOwner && selected.trait && selected.target) {
                    const auto ref = *selected.target;
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
                    auto pattern = methodPattern(ref);
                    if (!pattern) return deferred;
                    pattern->signature = traitSignature(ref, *selected.traitOwner, *selected.trait, pattern->parameters);
                    const ComptimeParameterList empty{};
                    return genericCall(file, id, call, expected, ref, fn, fn.comptimeParameters ? *fn.comptimeParameters : empty,
                        *pattern, mode, {}, deferred, selected.receiver, normalized ? &*normalized : nullptr);
                }
                if (member && selected.target && !selected.receiver.empty()) {
                    const auto ref = *selected.target;
                    const auto& fn = std::get<FunctionDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                    if (fn.comptimeParameters || runtimePacks(fn.parameters)) {
                        auto owner = record(file, member->operand).type;
                        if (member->dereference) owner = result.table.valueType(result.table[owner].parts.front());
                        if (const auto site = result.table[owner].declaration)
                            return genericMember(file, id, &call, expected, ref, fn, *site, owner, mode, selected.receiver);
                    }
                }
            }
            if (callee == deferred && function && function->comptimeParameters) {
                // Record places even when the pack's parameter types are still unknown.
                for (const auto& arg : call.arguments.items) if (arg.value) {
                    const auto& syntax = ast(file).exprs[arg.value->index].syntax;
                    if (
                        std::holds_alternative<CallExpr>(syntax)
                        || std::holds_alternative<MemberExpr>(syntax)
                        || std::holds_alternative<IndexExpr>(syntax)
                        || std::holds_alternative<NameExpr>(syntax)
                    ) expression(file, *arg.value);
                }
                const auto returns = type(identity(entry)->file, function->result);
                if (result.table[returns].name == "void") return returns;
            }
            if (callee == deferred || callee == error) {
                if (!normalized) for (const auto& arg : call.arguments.items)
                    if (arg.value && std::holds_alternative<CallExpr>(ast(file).exprs[arg.value->index].syntax)) expression(file, *arg.value);
                return callee;
            }
            const auto& shape = result.table[callee];
            if (shape.form == TypeForm::Iterator) {
                if (!call.arguments.items.empty()) return fail(call.arguments.at.source, "type.argument-count", "An iterator is resumed without arguments.");
                record(file, id).builtin = "iterator-resume";
                return result.table[shape.parts.back()].name == "^" ? shape.parts.front()
                    : iteratorStep(ast(file).exprs[id.index].source, shape.parts.front(), shape.parts.back());
            }
            if (shape.name == "^") return callee;
            if (shape.form != TypeForm::Function && shape.form != TypeForm::Closure)
                return fail(ast(file).exprs[call.callee.index].source, "type.not-callable", "A value of type " + diagnosticCode(result.table.spelling(callee)) + " cannot be called.");
            const auto diagnostics = result.diagnostics.size();
            if (!normalized) normalized = normalizeCall(file, call.arguments);
            if (!normalized) return result.diagnostics.size() == diagnostics ? deferred : error;
            const auto& selected = record(file, calleeID);
            if (selected.builtin == "fromBits" || selected.builtin == "toBits")
                return floatBitCall(file, id, *normalized, selected, std::get_if<MemberExpr>(&syntax));
            if (!normalized->pieces.empty())
                return fail(normalized->pieces.front().source, "type.argument-count", "This callable takes no compile-time arguments for the formatted string.");
            std::vector<std::size_t> slots;
            auto& checked = record(file, id);
            if (path || std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<MemberExpr>(syntax)) {
                const auto& selected = record(file, calleeID);
                if (selected.traitDeclaration) function = std::get_if<FunctionDecl>(&syntaxOf(*selected.traitDeclaration));
                else if (selected.target) function = std::get_if<FunctionDecl>(&syntaxOf(*selected.target));
                if (function || (path && path->segment.operation) || !selected.receiver.empty()) {
                    checked.target = selected.target;
                    checked.instance = selected.instance;
                    checked.receiver = selected.receiver;
                    checked.builtin = selected.builtin;
                    checked.dispatchSlot = selected.dispatchSlot;
                    checked.traitReceiver = selected.traitReceiver;
                    if (checked.target && index.cImports.external(*checked.target) && index.cImports.external(*checked.target)->function)
                        return cCall(file, id, *normalized, *checked.target, shape);
                }
            }
            const bool bound = function && !checked.receiver.empty();
            if (function && !bound && !function->parameters.items.empty() && function->parameters.items.front().receiver) {
                const auto& self = function->parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            if (!distribute(normalized->arguments, function ? &function->parameters : nullptr, shape.parts.size() - 1, slots, bound)) return error;
            checked.argumentSlots = slots;
            checked.arguments.emplace();
            const auto signature = current ? expressionPattern(file, calleeID) : callee;
            const auto& patterns = result.table[signature].parts;
            const bool knownSignature = result.table[signature].form == shape.form && patterns.size() == shape.parts.size();
            if (signature != callee) local.expressionPatterns[patternSite(file, id.index)] = knownSignature ? patterns.front() : inferred;
            bool argumentsOK = true;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                const auto& arg = normalized->arguments.items[i];
                if (const auto value = arg.value) {
                    checked.arguments->push_back({*value, arg.at.source, slots[i], normalized->frames[i].path});
                    const auto slot = slots[i] + 1;
                    const auto pattern = knownSignature ? patterns[slot] : inferred;
                    if (inExpansion(normalized->frames[i], [&] {
                        if (const auto actual = normalized->checked(i)) {
                            const auto& valueInfo = record(file, *value);
                            const auto want = result.table.valueType(shape.parts[slot]);
                            if (valueInfo.type == *actual && valueInfo.expected == want) return *actual;
                            return finish(file, *value, *actual, want, true);
                        }
                        return expression(file, *value, {shape.parts[slot], pattern}, true, parameterUse(function, slots[i], shape));
                    }) == error) argumentsOK = false;
                }
            }
            return argumentsOK ? shape.parts.front() : error;
        }

        inline Expected destructuredField(Expected owner, const NameIndex::TypeMembers& members, const SpelledName& field) {
            const auto found = members.names.find(field.symbol);
            if (found == members.names.end() && !members.completeBody) return fixedType(deferred);
            const auto spelling = std::string(interner.text(field.symbol));
            if (found == members.names.end() || found->second.kind != "field")
                return fixedType(fail(field.at.source, "type.destructuring-field", "The source type has no field named " + diagnosticCode(spelling) + "."));
            if (!memberVisible(members, field.symbol, field.at.source))
                return fixedType(fail(field.at.source, "type.private-field", "Field " + diagnosticCode(spelling) + " is private here."));
            return memberTypes(owner, declarationType(std::get<DeclarationRef>(*found->second.identity)));
        }

        inline void destructuring(FileID file, const DestructuringStmt& stmt) {
            const auto source = expression(file, stmt.initializer);
            if (source == deferred || source == error) return;
            const Expected owner{source, expressionPattern(file, stmt.initializer)};
            const auto& shape = result.table[source];
            const auto* members = membersOf(source);
            const auto at = ast(file).exprs[stmt.initializer.index].source;
            if (members && (!members->completeBody || !concreteType(source))) return;
            if ((!members || members->enumeration) && !(stmt.positional && shape.form == TypeForm::Array)) {
                fail(at, "type.destructuring-source", stmt.positional ? "Positional destructuring needs a positional type or a fixed array." : "Named destructuring requires a compound value.");
                return;
            }
            if (stmt.positional) {
                if (members)
                    for (const auto ref : members->fields) {
                        const auto& field = fieldBinding(ref);
                        if (field.name && !memberVisible(*members, field.name->symbol, at)) {
                            fail(at, "type.private-field", "All fields must be visible for positional destructuring.");
                            return;
                        }
                    }
                const auto length = members ? members->fields.size() : shape.length.value_or(0);
                if (stmt.bindings.size() != length) {
                    fail(at, "type.destructuring-count", "The number of bindings must equal the number of elements.");
                    return;
                }
            }
            for (std::size_t i = 0; i < stmt.bindings.size(); ++i) {
                const auto [name, field] = stmt.names(stmt.bindings[i]);
                if (!name) continue;
                auto element = fixedType(deferred);
                if (!members) element = {shape.parts.front(), elementPattern(owner.pattern)};
                else if (stmt.positional) element = memberTypes(owner, declarationType(members->fields[i]));
                else if (field) element = destructuredField(owner, *members, *field);
                bind(*name, bindingType(element, stmt.mutableBindings));
            }
        }

        inline std::optional<ControlTarget> checkExit(FileID file, SourceRange at, const std::optional<SpelledName>& label, std::optional<ExprID> value, bool continuing) {
            for (std::size_t n = controls.size(); n > 0; --n) {
                const auto frame = controls[n - 1];
                if (label) {
                    if (!frame.label || frame.label->symbol != label->symbol) continue;
                }
                else if (value && frame.kind == ControlKind::PayloadlessHandler) {
                    fail(at, "type.unwrap-block-value", "The success variant has no payload, so this block handler cannot supply a value.");
                    return {};
                }
                else if (frame.kind != (value ? ControlKind::Value : ControlKind::Loop)) continue;
                if ((value && frame.kind != ControlKind::Value) || (continuing && frame.kind != ControlKind::Loop) || (!value && frame.kind == ControlKind::Value)) {
                    fail(at, "type.break-target", "This exit cannot supply the value required by its target.");
                    return {};
                }
                if (value) {
                    const auto typed = expression(file, *value, frame.expected.type == inferred ? fixedType(deferred) : frame.expected);
                    const auto actual = convertedType(file, *value, typed);
                    controls[n - 1].value = frame.value == deferred ? actual : commonResult(at, frame.value, actual, frame.expected.type);
                    controls[n - 1].values.push_back(*value);
                }
                if (reachable) {
                    if (continuing) controls[n - 1].continues = true;
                    else controls[n - 1].exits = true;
                }
                if (operatorOperandRange && (value || reachable)) {
                    const auto* expr = std::get_if<ExprID>(&frame.target.node);
                    operandExits.push_back(expr ? ast(file).exprs[expr->index].source : ast(file).stmts[std::get<StmtID>(frame.target.node).index].source);
                }
                return frame.target;
            }
            if (!label) fail(at, "type.break-target", "There is no enclosing target for this exit.");
            return {};
        }

        inline Expected successType(SourceRange at, Expected input, std::vector<DeclarationRef>& failures) {
            const auto source = input.type;
            if (source == deferred || source == error) return input;
            if (result.table[source].form == TypeForm::Nullable) return {result.table[source].parts.front(), elementPattern(input.pattern)};
            if (const auto* members = membersOf(source); members && members->enumeration) {
                if (!members->complete && result.table[source].parts.empty()) return fixedType(deferred);
                std::optional<Expected> success;
                for (auto ref : members->blocks) {
                    const auto& decl = std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                    bool failing = false;
                    for (std::size_t i = 0; i < decl.body.variants.size(); ++i) {
                        const auto* variant = std::get_if<Variant>(&decl.body.variants[i]);
                        if (!variant) { failing = true; continue; }
                        if (failing) failures.push_back({ref.file, ref.declaration, i});
                        else success = variant->payload ? memberTypes(input, type(ref.file, *variant->payload)) : fixedType(result.table.primitive("void"));
                    }
                }
                if (!failures.empty() && success) return *success;
            }
            return fixedType(fail(at, "type.unwrap", "Unwrapping requires a nullable value or an enum with failure variants."));
        }

        inline std::vector<std::optional<GenericBodyChecks::WrittenType>> definitionArgumentTypes(
            FileID file, ExprID callee, const Arguments& args, TypeChecker& evaluation
        ) {
            const auto* ref = identity(use(file, callee));
            if (!ref || index.cImports.external(*ref) || owners.contains({ref->file, ref->declaration.index})
                || typeArguments(file, callee)) return {};
            const auto* fn = std::get_if<FunctionDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
            if (!fn || fn->comptimeParameters || !fn->parameters.errors.empty()) return {};
            if (std::ranges::any_of(fn->parameters.items, [](const auto& param) { return param.receiver || param.pack; })
                || std::ranges::any_of(args.items, &Argument::expansion)) return {};
            std::vector<std::size_t> slots;
            const bool distributed = evaluation.distribute(args, &fn->parameters, fn->parameters.items.size(), slots);
            evaluation.result.diagnostics.clear();
            if (!distributed) return {};
            std::vector<std::optional<GenericBodyChecks::WrittenType>> types;
            for (const auto slot : slots) {
                const auto& parameter = fn->parameters.items[slot];
                types.push_back(parameter.type ? std::optional{GenericBodyChecks::WrittenType{ref->file, *parameter.type}} : std::nullopt);
            }
            return types;
        }

        inline bool equivalentDefinitionTypes(FileID file, TypeID left, TypeID right) {
            const auto diagnostics = result.diagnostics.size();
            bool same = false;
            try {
                auto a = result.table.valueType(type(file, left));
                auto b = result.table.valueType(type(file, right));
                if (a != b) {
                    std::map<ID, ID> checked;
                    a = canonicalDefinitionType(a, checked);
                    b = canonicalDefinitionType(b, checked);
                }
                same = a == b && a.index > inferred.index && (concreteType(a)
                    || (!hasTypeArgument(a, deferred) && !hasTypeArgument(a, error) && !hasTypeArgument(a, inferred)));
            } catch (const InstantiationLimit&) {
                // The declaration's own pass reports its instantiation limit.
            }
            const bool valid = result.diagnostics.size() == diagnostics;
            result.diagnostics.resize(diagnostics);
            return same && valid;
        }

        // Only send substitution-independent inputs to the same constant
        // evaluator used by ordinary conditions. Its typed records stay private.
        inline bool definitionConditionInput(FileID file, ExprID id, TypeChecker& evaluation) {
            const auto& syntax = ast(file).exprs[ungroup(file, id).index].syntax;
            auto eligible = [&](ExprID operand) { return definitionConditionInput(file, operand, evaluation); };
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax))
                return literal->tokenKind == TokenKind::Integer || literal->tokenKind == TokenKind::Float;
            if (const auto* op = std::get_if<PrefixExpr>(&syntax)) {
                const auto operation = interner.text(op->operation);
                return (operation == "!" || operation == "+" || operation == "-") && eligible(op->operand);
            }
            if (const auto* op = std::get_if<BinaryExpr>(&syntax)) return eligible(op->left) && eligible(op->right);
            if (const auto* op = std::get_if<ComparisonExpr>(&syntax)) {
                const auto* left = std::get_if<ExprID>(&op->left);
                const auto* right = std::get_if<ExprID>(&op->right);
                return left && right && eligible(*left) && eligible(*right);
            }
            if (!std::holds_alternative<NameExpr>(syntax)) return false;
            const auto* entry = use(file, ungroup(file, id));
            if (!entry) return false;
            if (entry->target.kind == "literal") return true;
            const auto* ref = identity(entry);
            if (!ref || (entry->target.binding && exposures.contains({ref->file, entry->target.binding->begin}))) return false;
            const Key key{ref->file, ref->declaration.index, ref->declarator};
            const auto known = result.globalConstants.find(key);
            if (known == result.globalConstants.end()) return false;
            const auto& value = result.table[known->second];
            if (value.parts.empty() || !value.bits || result.table[value.parts.front()].name != "bool") return false;
            const auto declared = global.declared.find(key);
            if (declared == global.declared.end() || result.table[declared->second].name != "bool") return false;
            const auto& variable = std::get<VariableDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
            const auto init = variable.declarators[ref->declarator].initializer;
            evaluation.prepareDefinitionEvaluation(ref->file);
            const auto boolean = evaluation.result.table.primitive("bool");
            evaluation.global.declared.emplace(key, boolean);
            evaluation.global.initialized.insert(key);
            evaluation.record(ref->file, init).type = boolean;
            evaluation.setConstant(ref->file, init, evaluation.result.table.valueArgument(boolean, value.bits.value()));
            return true;
        }

        inline BranchChoice chooseBranch(FileID file, SourceRange at, const ConditionHead& head, BodySyntax yes, std::optional<BodySyntax> no) {
            conditionHead(file, head);
            const auto known = canSelectCompileTimeBranch(head, runtimeElseIf == Site{file, at.begin})
                ? knownCondition(file, head.condition) : std::nullopt;
            // A default body can depend on the implementation even without
            // generic parameters. Neither arm has been selected at this point.
            if (!known && validatingDefault() && pendingConstant(file, head.condition)) return {{}, true};
            record(file, head.condition).compileTimeBranch = known;
            markBranch(bodyRange(file, yes), !known || *known);
            if (no) markBranch(bodyRange(file, *no), !known || !*known);
            if (known == false) warnDiscarded(file, yes, false);
            if (known == true && no) warnDiscarded(file, *no, true);
            return {known};
        }

        inline void conditionHead(FileID file, const ConditionHead& head) {
            const auto source = constantExpression(file, head.condition, fixedType(deferred));
            if (!head.type) { condition(file, head.condition, source); return; }
            std::vector<DeclarationRef> failures;
            const auto success = successType(head.at.source, {source, expressionPattern(file, head.condition)}, failures);
            const auto declared = type(file, *head.type);
            const auto want = result.table.valueType(declared);
            if (result.table[success.type].name == "void" && want == inferred) {
                fail(head.at.source, "type.unwrap-binding", "This success variant has no payload to bind.");
            }
            else if (!result.table.accepts(want, success.type, false)) fail(head.at.source, "type.unwrap-binding", "The success value does not match the declared binding type.");
            record(file, head.condition).unwrapBindingPayload = success.type;
            const auto binding = want == inferred ? success : Expected{declared, writtenPattern(file, *head.type, declared)};
            bind(head.name, bindingType(binding, writtenMutableType(file, *head.type)));
        }

        inline std::optional<bool> packLoop(FileID file, StmtID id, const ForStmt& loop, const IteratorFor& head, ID returns) {
            auto iterable = ungroup(file, head.iterable);
            const auto& syntax = ast(file).exprs[iterable.index].syntax;
            const auto* postfix = std::get_if<PostfixExpr>(&syntax);
            const auto* prefix = std::get_if<PrefixExpr>(&syntax);
            const bool grant = postfix && interner.text(postfix->operation) == "!";
            const bool consume = prefix && interner.text(prefix->operation) == "~";
            if (grant) iterable = ungroup(file, postfix->operand);
            if (consume) iterable = ungroup(file, prefix->operand);
            const auto* name = use(file, iterable);
            if (!name || name->target.kind != "pack" || !name->target.binding) return {};
            const auto pack = packBinding(name);
            if (result.table[pack].form != TypeForm::Pack) {
                if (selectedPackElement(*name)) return {};
                return true;
            }
            const auto at = ast(file).stmts[id.index].source;
            const Site site{name->target.binding->file, name->target.binding->begin};
            const bool runtime = runtimePackBindings.contains(site);
            const auto& elements = result.table[pack].parts;
            const bool mut = head.type && writtenMutableType(file, *head.type);
            if (consume || (mut && (!runtime || !grant))) {
                fail(head.at.source, "type.pack-iteration", consume ? "A loop cannot consume a parameter pack."
                    : runtime ? "A mutable view requires mutable access to the pack." : "A compile-time loop variable cannot be mutable.");
                return true;
            }
            auto& checked = statementRecord(file, id);
            checked.packIterations = elements.size();
            checked.runtimePack = runtime;
            const auto want = head.type ? result.table.valueType(type(file, *head.type)) : deferred;
            controls.push_back({ControlKind::Loop, loop.label, {id}});
            bool reachesNext = true;
            const bool entry = reachable;
            for (std::size_t i = 0; i < elements.size(); ++i) {
                auto frame = expansionContext();
                frame.path.emplace_back(at.begin, i);
                const auto element = elements[i];
                auto savedScope = local;
                reachable = entry && reachesNext;
                const bool end = inExpansion(frame, [&] {
                    if (runtime) {
                        if (mut && result.table[element].form != TypeForm::Mutable)
                            fail(head.at.source, "type.pack-iteration", "This pack does not provide mutable views.");
                        if (!result.table.accepts(want, element, true)) fail(head.at.source, "type.pack-iteration", "This pack element does not have the declared loop variable type.");
                    }
                    bind(head.name, fixedType(runtime ? bindingType(element, mut) : element));
                    return statement(file, loop.body, returns);
                });
                local = std::move(savedScope);
                reachesNext = reachesNext && (end || controls.back().continues);
                controls.back().continues = false;
            }
            const bool exits = controls.back().exits;
            controls.pop_back();
            reachable = entry;
            return reachesNext || exits;
        }

        inline bool statement(FileID file, StmtID id, ID returns, bool* specializedExit = nullptr) {
            bool specialized = false;
            const bool normal = checkStatement(file, id, returns, specialized);
            statementRecord(file, id).type = result.table.primitive(normal ? "void" : "^");
            if (specializedExit) *specializedExit = !normal && specialized;
            return normal;
        }

        inline bool checkStatement(FileID file, StmtID id, ID returns, bool& specialized) {
            const auto& node = ast(file).stmts[id.index];
            const auto& syntax = node.syntax;
            if (const auto* block = std::get_if<BlockStmt>(&syntax)) {
                const bool entry = reachable;
                if (reachable && block->hole) mayReturn = true;
                bool normal = !block->hole;
                bool warn = entry && normal && !validatingDefault();
                for (auto item : block->statements) {
                    reachable = entry && normal;
                    if (warn && !normal && !specialized) {
                        const auto first = ast(file).stmts[item.index].source;
                        const auto last = ast(file).stmts[block->statements.back().index].source;
                        if (last.end > first.begin && unreachableWarnings.emplace(file, first.begin).second)
                            result.diagnostics.push_back({"flow.unreachable", "Unreachable code.", {file, first.begin, last.end}, {}, DiagnosticSeverity::Warning});
                        warn = false;
                    }
                    bool depends = false;
                    if (!statement(file, item, returns, &depends)) {
                        if (normal || specialized) specialized = depends;
                        normal = false;
                    }
                }
                reachable = entry;
                return normal;
            }
            else if (const auto* decl = std::get_if<DeclarationStmt>(&syntax)) {
                declaration(file, decl->declaration, true);
                if (const auto* vars = std::get_if<VariableDecl>(&ast(file).decls[decl->declaration.index].syntax))
                    for (const auto& item : vars->declarators)
                        if (result.table[record(file, item.initializer).type].name == "^") return false;
            }
            else if (const auto* unpack = std::get_if<DestructuringStmt>(&syntax)) {
                destructuring(file, *unpack);
            }
            else if (const auto* jump = std::get_if<BreakStmt>(&syntax)) {
                statementRecord(file, id).target = checkExit(file, node.source, jump->label, jump->value, false);
                return false;
            }
            else if (const auto* next = std::get_if<ContinueStmt>(&syntax)) {
                statementRecord(file, id).target = checkExit(file, node.source, next->label, {}, true);
                return false;
            }
            else if (const auto* suspend = std::get_if<YieldStmt>(&syntax)) {
                if (!yielding) {
                    fail(node.source, "type.yield-context", "A yield statement is only valid in a generator function.");
                    if (suspend->value) expression(file, *suspend->value);
                } else if (suspend->value) {
                    const auto value = expression(file, *suspend->value, *yielding);
                    return result.table[value].name != "^";
                } else if (yielding->type.index > inferred.index && result.table[yielding->type].name != "void") {
                    fail(node.source, "type.yield-value", "A yield value of type " + diagnosticCode(result.table.spelling(yielding->type)) + " is required.");
                }
            }
            else if (const auto* ret = std::get_if<ReturnStmt>(&syntax)) {
                if (operatorOperandRange) operandExits.emplace_back();
                if (result.table[returns].name == "^") {
                    if (!ret->value || result.table[expression(file, *ret->value)].name != "^")
                        fail(node.source, "type.noreturn", "A function returning `^` cannot return.");
                }
                else if (ret->value) {
                    const auto type = expression(file, *ret->value, returns == error ? unboundOperand() : Expected{returns, returnPattern});
                    if (reachable && result.table[type].name != "^") mayReturn = true;
                }
                else if (returns != deferred && returns != error && result.table[returns].name != "void")
                    fail(node.source, "type.return-value", "A return value of type " + diagnosticCode(result.table.spelling(returns)) + " is required.");
                else if (reachable) mayReturn = true;
                return false;
            }
            else if (const auto* body = std::get_if<ExpressionBodyStmt>(&syntax)) {
                const auto type = expression(file, body->expression, returns == error ? unboundOperand() : Expected{returns, returnPattern});
                if (reachable && result.table[type].name != "^") mayReturn = true;
                return false;
            }
            else if (const auto* stmt = std::get_if<ExpressionStmt>(&syntax))
                return result.table[expression(file, stmt->expression, fixedType(deferred), false, ExpressionUse::Discarded)].name != "^";
            else if (const auto* branch = std::get_if<IfStmt>(&syntax)) {
                const auto [known, pending] = chooseBranch(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                if (pending) return false;
                controls.push_back({ControlKind::Statement, branch->label, {id}});
                bool yesDepends = false, noDepends = false;
                const bool yes = (!known || *known) && statement(file, branch->thenBranch, returns, &yesDepends);
                const auto saved = runtimeElseIf;
                if (!known && branch->otherwise) runtimeElseIf = Site{file, bodyRange(file, *branch->otherwise).begin};
                const bool no = (!known || !*known) && (!branch->otherwise || statement(file, *branch->otherwise, returns, &noDepends));
                runtimeElseIf = saved;
                const bool exits = controls.back().exits;
                controls.pop_back();
                // A fallback after a compile-time guard can still run for a
                // different type or trait implementation. A literal is invariant.
                specialized = yesDepends || noDepends;
                if (known && current && current->contains(node.source)) {
                    const auto* guard = use(file, ungroup(file, branch->head.condition));
                    if (!guard || guard->target.kind != "literal") specialized = true;
                }
                return result.table[record(file, branch->head.condition).type].name != "^" && (yes || no || exits);
            }
            else if (const auto* loop = std::get_if<ForStmt>(&syntax)) {
                // The condition or a reachable break can depend on the instance.
                // Only GenericBodyChecks may diagnose its unreachable tail.
                specialized = current && current->contains(node.source);
                if (loop->head) if (const auto* iterator = std::get_if<IteratorFor>(&*loop->head))
                    if (const auto unrolled = packLoop(file, id, *loop, *iterator, returns)) return *unrolled;
                controls.push_back({ControlKind::Loop, loop->label, {id}});
                const bool entry = reachable;
                bool canFinish = loop->head.has_value();
                bool enters = true;
                if (loop->head) {
                    if (const auto* c = std::get_if<CStyleFor>(&*loop->head)) {
                        if (c->initializer) std::visit(
                            [&](auto init) {
                                if constexpr (std::is_same_v<decltype(init), DeclID>) {
                                    declaration(file, init, true);
                                    if (const auto* vars = std::get_if<VariableDecl>(&ast(file).decls[init.index].syntax))
                                        for (const auto& item : vars->declarators)
                                            if (result.table[record(file, item.initializer).type].name == "^") enters = false;
                                }
                                else enters = result.table[expression(file, init)].name != "^";
                            },
                            *c->initializer
                        );
                        const auto value = expression(file, c->condition);
                        condition(file, c->condition, value);
                        enters &= result.table[value].name != "^";
                        const auto bits = result.table[value].name == "bool" ? record(file, c->condition).constantBits : std::nullopt;
                        if (enters && bits && !*bits) warnDiscarded(file, loop->body, false);
                        canFinish = enters && (!bits || !*bits);
                        enters &= !bits || *bits;
                        reachable = entry && enters;
                        if (c->step) expression(file, *c->step);
                    }
                    else if (const auto* head = std::get_if<ConditionHead>(&*loop->head)) {
                        conditionHead(file, *head);
                        const auto value = record(file, head->condition).type;
                        const auto bits = !head->type && result.table[value].name == "bool"
                            ? record(file, head->condition).constantBits : std::nullopt;
                        enters = result.table[value].name != "^";
                        if (enters && bits == false) warnDiscarded(file, loop->body, false);
                        canFinish = enters && bits != true;
                        enters &= bits != false;
                    }
                    else if (const auto* iterator = std::get_if<IteratorFor>(&*loop->head)) {
                        const bool mut = iterator->type && writtenMutableType(file, *iterator->type);
                        const auto binding = iterator->type ? type(file, *iterator->type) : inferred;
                        const auto bound = result.table.valueType(binding);
                        const auto iterable = ungroup(file, iterator->iterable);
                        const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[iterable.index].syntax);
                        ID source = deferred;
                        if (range && range->first && range->last) {
                            const auto hint = bound != inferred ? bound : deferred;
                            if (iterator->name && hint == deferred && literals(file).matches(*range->first) && literals(file).matches(*range->last))
                                fail(node.source, "type.iteration-type", "Give the loop variable a type to determine the range bounds.");
                            const auto form = range->inclusive ? TypeForm::InclusiveRange : TypeForm::Range;
                            source = expression(file, iterator->iterable, fixedType(hint == deferred ? deferred : result.table.wrap(form, hint)));
                        } else source = expression(file, iterator->iterable);
                        const auto iter = iteratorType(file, iterator->iterable, source, mut);
                        loopBinding(file, id, *iterator, source, iter, binding, mut);
                        if (result.table[iter].form == TypeForm::Iterator) canFinish = result.table[result.table[iter].parts.back()].name != "^";
                        else if (result.table[iter].name == "^") enters = canFinish = false;
                    }
                    else if (const auto* range = std::get_if<RangeFor>(&*loop->head)) {
                        const auto source = expression(file, range->range);
                        statementRecord(file, id).iterator = iteratorType(file, range->range, source, false);
                    }
                }
                reachable = entry && enters;
                statement(file, loop->body, returns);
                reachable = entry;
                const bool exits = controls.back().exits;
                controls.pop_back();
                return canFinish || exits;
            }
            return true;
        }

        inline void functionBody(FileID file, const FunctionDecl& fn, ID callable, bool entryPoint = false) {
            auto parts = result.table[callable].parts;
            if (parts.empty()) {
                parts.push_back(requireWrittenCallableType(file, fn.result, type(file, fn.result), true));
                for (const auto& p : fn.parameters.items)
                    parts.push_back(p.type ? requireWrittenCallableType(file, *p.type, type(file, *p.type), false) : deferred);
            }
            callableBody(file, fn, parts, entryPoint);
        }

        inline bool validateSpecializedAlias(FileID file, TypeID id) {
            const auto at = ast(file).types[id.index].source;
            return !current || !current->contains(at) || !usesTypeAlias(at) || type(file, id) != error;
        }

        template<typename Callable>
        inline void callableBody(FileID file, const Callable& fn, const std::vector<ID>& parts, bool entryPoint = false) {
            // Deduction matches the expanded type. Once the arguments are
            // known, also check requirements attached to the written aliases.
            const std::optional<TypeID> output = fn.result;
            if (output && !validateSpecializedAlias(file, *output)) return;
            for (const auto& param : fn.parameters.items)
                if (param.type && !validateSpecializedAlias(file, *param.type)) return;
            const bool packed = current && runtimePacks(fn.parameters);
            for (std::size_t i = 0; i < fn.parameters.items.size(); ++i) {
                const auto& param = fn.parameters.items[i];
                const bool mut = mutableParameter(file, param);
                std::vector<ID> elements;
                if (packed) {
                    for (std::size_t j = 0; j < current->parameterSlots.size(); ++j)
                        if (current->parameterSlots[j] == i) elements.push_back(bindingType(parts[j + 1], mut));
                }
                else if (i + 1 < parts.size()) elements.push_back(bindingType(parts[i + 1], mut));
                if (param.pack) {
                    if (param.name) runtimePackBindings.emplace(file, param.name->at.source.begin);
                    bind(param.name, fixedType(result.table.pack(std::move(elements))));
                    if (packed && !param.defaults.empty()) {
                        std::size_t element = 0;
                        for (std::size_t j = 0; j < current->parameterSlots.size(); ++j) {
                            if (current->parameterSlots[j] != i) continue;
                            if (element < param.defaults.size())
                                checkDefault(file, param.defaults[element], fixedType(result.table.valueType(parts[j + 1])));
                            ++element;
                        }
                    }
                    continue;
                }
                if (elements.size() != 1) continue;
                const auto binding = elements.front();
                const auto pattern = param.type ? writtenPattern(file, *param.type, binding) : ownerPattern(binding);
                bind(param.name, {binding, bindingType(pattern, mut)});
                for (auto value : param.defaults) checkDefault(file, value, {binding, pattern});
            }
            if (fn.body) {
                const auto pattern = output ? writtenPattern(file, *output, parts.front()) : parts.front();
                const auto generator = generatorType(file, *fn.body, {parts.front(), pattern}, fn.parameters);
                const auto savedYield = std::exchange(yielding, generator.yielded);
                const auto savedReturn = std::exchange(returnType, generator.returned.type);
                const auto savedPattern = std::exchange(returnPattern, generator.returned.pattern);
                auto savedControls = std::exchange(controls, {});
                const auto entry = std::exchange(reachable, true);
                const auto at = ast(file).stmts[fn.body->index].source;
                const auto outerReturn = std::exchange(mayReturn, false);
                const auto before = result.diagnostics.size();
                const bool fallsThrough = statement(file, *fn.body, returnType);
                const auto& resultType = result.table[returnType];
                if (fallsThrough && returnType.index > inferred.index && resultType.name != "void" && !index.files.at(file)->hasError(at))
                    fail(closing(at), "type.return-path", "The end of this function is reachable without a return value.");
                if constexpr (std::is_same_v<Callable, FunctionDecl>) {
                    if (!yielding && !fallsThrough && !mayReturn && fn.name && !current && !validatingDefault()
                        && returnType.index > inferred.index && resultType.name != "^"
                        && !entryPoint
                        && !index.files.at(file)->hasError(at)
                        && std::none_of(result.diagnostics.begin() + before, result.diagnostics.end(),
                            [](const Diagnostic& d) { return d.severity == DiagnosticSeverity::Error; }))
                        result.diagnostics.push_back(neverReturnsWarning(ast(file).types[fn.result.index].source));
                }
                mayReturn = outerReturn;
                reachable = entry;
                controls = std::move(savedControls);
                returnType = savedReturn;
                returnPattern = savedPattern;
                yielding = savedYield;
            }
        }

    };
} // namespace AOO::Frontend