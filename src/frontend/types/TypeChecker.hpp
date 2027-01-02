#pragma once

#include "CallChecker.hpp"

namespace AOO::Frontend {
    struct TypeChecker : CallChecker<TypeChecker> {
        friend struct PackChecker<TypeChecker>;
        friend struct TypeSpecialization<TypeChecker>;
        friend struct DeclarationResolution<TypeChecker>;
        friend struct ReflectionChecker<TypeChecker>;
        friend struct TypeExpressions<TypeChecker>;
        friend struct TraitMatching<TypeChecker>;
        friend struct OperatorChecker<TypeChecker>;
        friend struct MemberChecker<TypeChecker>;
        friend struct DeclarationChecker<TypeChecker>;
        friend struct OperandChecker<TypeChecker>;
        friend struct InitializerChecker<TypeChecker>;
        friend struct ComparisonChecker<TypeChecker>;
        friend struct ExpressionOperands<TypeChecker>;
        friend struct ExpressionChecker<TypeChecker>;
        friend struct ArgumentDeduction<TypeChecker>;
        friend struct PackCalls<TypeChecker>;
        friend struct CallChecker<TypeChecker>;

        inline TypeChecker(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner,
            std::size_t depth, llvm::function_ref<void()> checkpoint = {}) :
            CallChecker(index, names, interner, depth), checkpoint(checkpoint)
        {}

        llvm::function_ref<void()> checkpoint;

        std::set<ID> iteratorSignatureTypes;
        std::set<ID> pendingIteratorImplementations;
        std::set<ID> checkedIteratorImplementations;
        bool checkingImplementationSignatures = false;

        inline void requireIteratorImplementation(ID owner) {
            if (result.table[owner].form == TypeForm::Iterator
                && !checkingImplementationSignatures && !checkingDefinitions && !speculative
                && iteratorSignatureTypes.erase(owner)) pendingIteratorImplementations.insert(owner);
        }

        inline void checkConcreteImplementations(ID owner) {
            if (result.table[owner].form == TypeForm::Iterator
                && (iteratorSignatureTypes.contains(owner) || !checkedIteratorImplementations.insert(owner).second)) return;
            // Eagerly checking an iterator trait's signatures can describe a
            // new iterator (for example, indexed items). That declaration
            // alone does not instantiate the trait again for the new type.
            const auto first = result.table.size();
            const auto saved = std::exchange(checkingImplementationSignatures, true);
            validateImplementations(owner);
            checkingImplementationSignatures = saved;
            for (auto i = first; i < result.table.size(); ++i)
                if (result.table[ID{i}].form == TypeForm::Iterator) iteratorSignatureTypes.insert(ID{i});
        }

        inline void markStoredGlobalValue(FileID file, ExprID id) {
            id = ungroup(file, id);
            storedGlobalValues.emplace(file, id.index);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            const auto arm = [&](BodySyntax body) {
                if (const auto* value = std::get_if<ExprID>(&body)) markStoredGlobalValue(file, *value);
            };
            if (const auto* value = std::get_if<ConstructionExpr>(&syntax)) markStoredGlobalValue(file, value->initializer);
            else if (const auto* init = std::get_if<InitializerExpr>(&syntax)) {
                for (const auto& item : init->items) if (item.value && !item.spread) markStoredGlobalValue(file, *item.value);
            }
            else if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                arm(branch->thenBranch);
                arm(branch->otherwise);
            }
            else if (const auto* match = std::get_if<MatchExpr>(&syntax)) {
                for (const auto& candidate : match->body.arms) arm(candidate.body);
            }
            else if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                // A call-shaped construction can be an enum variant. Other
                // calls cannot produce a compile-time known global value.
                storedGlobalValues.emplace(file, ungroup(file, call->callee).index);
                for (const auto& arg : call->arguments.items) if (arg.value) markStoredGlobalValue(file, *arg.value);
            }
        }

        inline ProgramTypes check(GenericDefinitions* definitions = nullptr, bool editorActions = false,
            const CursorBody* cursor = nullptr, bool memoryLayouts = false) try {
            cursorBody = cursor;
            recordEditorActions = editorActions;
            recordMemoryLayouts = memoryLayouts;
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
                if (checkpoint) checkpoint();
                checkWrittenAuto(file);
                for (const auto root : input->ast.declarations)
                    if (const auto* vars = std::get_if<VariableDecl>(&input->ast.decls[root.index].syntax))
                        for (const auto& item : vars->declarators)
                            if (!item.comptimeParameters) markStoredGlobalValue(file, item.initializer);
                result.files[file].expressions.resize(input->ast.exprs.size());
                literalSubtrees[file].resize(input->ast.exprs.size());
                auto& uses = parameterUses[file];
                auto& typed = typedUses[file];
                auto& aliases = aliasUses[file];
                for (const auto& name : names.at(file).uses) {
                    if ((name.target.kind == "comptime-parameter" || name.target.kind == "pack") && name.target.binding) uses.push_back(&name);
                    if (name.target.binding) typed.push_back(&name);
                    if (const auto* ref = identity(&name)) {
                        const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref));
                        if (alias && !alias->trait) aliases.push_back(name.range.begin);
                    }
                }
                std::ranges::sort(aliases);
                std::ranges::sort(uses, {}, [](const NameUse* name) { return name->range.begin; });
                std::ranges::sort(typed, {}, [](const NameUse* name) { return name->range.begin; });
                std::vector<SourceRange> typeOperands;
                for (const auto& node : input->ast.types) {
                    if (const auto* of = std::get_if<TypeOf>(&node.syntax)) typeOperands.push_back(input->ast.exprs[of->expression.index].source);
                    if (const auto* path = std::get_if<PathType>(&node.syntax))
                        if (const auto* base = std::get_if<ExprID>(&path->base)) typeOperands.push_back(input->ast.exprs[base->index].source);
                }
                std::ranges::sort(typeOperands);
                SourceRangeIndex unevaluatedRanges;
                for (auto at : typeOperands) unevaluatedRanges.append(at.begin, at.end);
                for (std::size_t i = 0; i < input->ast.stmts.size(); ++i) {
                    const auto& node = input->ast.stmts[i];
                    if (const auto* branch = std::get_if<IfStmt>(&node.syntax))
                        indexGuard(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                    if (std::holds_alternative<ForStmt>(node.syntax)) loopRanges[file].emplace_back(node.source, StmtID{i});
                }
                if (const auto loops = loopRanges.find(file); loops != loopRanges.end())
                    std::ranges::sort(loops->second, {}, [](const auto& loop) {
                        return std::pair{loop.first.begin, std::numeric_limits<std::size_t>::max() - loop.first.end};
                    });
                for (const auto& node : input->ast.exprs) {
                    if (const auto* branch = std::get_if<IfExpr>(&node.syntax))
                        indexGuard(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                    if (const auto* match = std::get_if<MatchExpr>(&node.syntax)) {
                        auto& arms = matchArmRanges[file].emplace_back();
                        for (const auto& arm : match->body.arms) arms.push_back(bodyRange(file, arm.body));
                    }
                    const auto* prefix = std::get_if<PrefixExpr>(&node.syntax);
                    if (!prefix) continue;
                    const auto op = interner.text(prefix->operation);
                    if (op != "&" && op != "~") continue;
                    if (unevaluatedRanges.contains(node.source)) continue;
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
                        blockStatements[file].emplace_back(stmt.source, child);
                        const auto* decl = std::get_if<DeclarationStmt>(&item.syntax);
                        if (!decl) continue;
                        const auto* alias = std::get_if<AliasDecl>(&input->ast.decls[decl->declaration.index].syntax);
                        if (alias && alias->trait)
                            localTraits[file].emplace_back(SourceRange{file, item.source.end, stmt.source.end}, DeclarationRef{file, decl->declaration});
                    }
                }
                for (std::size_t i = 0; i < input->ast.stmts.size(); ++i) {
                    const auto& syntax = input->ast.stmts[i].syntax;
                    if (std::holds_alternative<BreakStmt>(syntax) || std::holds_alternative<ContinueStmt>(syntax))
                        jumpStatements[file].push_back(StmtID{i});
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
                for (auto ref : members.methods) owners.emplace(Site{ref.file, ref.declaration.index}, owner);
                const auto complement = findOperator(members.operators, "!", 1, 0);
                for (auto ref : members.operators) {
                    owners.emplace(Site{ref.file, ref.declaration.index}, owner);
                    const auto& op = operatorDecl(ref);
                    if (!op.operation.spelling || interner.text(*op.operation.spelling) != "if") continue;
                    const auto at = op.operation.at.source;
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
                checkMemberNames(members);
                const auto& firstBlock = ast(owner.first).decls[owner.second];
                const auto* r = std::get_if<TypeDecl>(&firstBlock.syntax);
                const auto& params = r ? r->parameters : std::get<EnumDecl>(firstBlock.syntax).parameters;
                if (params) collectParameters(owner, *params, typeParameters);
                const auto found = typeParameters.find(owner);
                const auto firstBody = r ? r->body.at.source : std::get<EnumDecl>(firstBlock.syntax).body.at.source;
                if (index.files.at(owner.first)->hasError({owner.first, firstBlock.source.begin, firstBody.begin})) continue;
                for (auto block : members.blocks) {
                    if (block == DeclarationRef{owner.first, DeclID{owner.second}}) continue;
                    const auto& currentBlock = ast(block.file).decls[block.declaration.index];
                    const auto* record = std::get_if<TypeDecl>(&currentBlock.syntax);
                    const auto& list = record ? record->parameters : std::get<EnumDecl>(currentBlock.syntax).parameters;
                    const auto body = record ? record->body.at.source : std::get<EnumDecl>(currentBlock.syntax).body.at.source;
                    if (index.files.at(block.file)->hasError({block.file, currentBlock.source.begin, body.begin})) continue;
                    const auto mismatch = [&] {
                        fail(currentBlock.source, "type.block-parameters",
                            "All declaration blocks of a type must declare the same compile-time parameters.", {},
                            {{firstBlock.source, "Compile-time parameters of the type"}});
                    };
                    if (list.has_value() != params.has_value() || (list && list->items.size() != params->items.size())) {
                        mismatch();
                        continue;
                    }
                    if (!list || found == typeParameters.end()) continue;
                    for (std::size_t i = 0; i < list->items.size(); ++i)
                        if (const auto& name = list->items[i].name) global.bindings.emplace(Site{block.file, name->at.source.begin}, found->second.parameters[i]);
                    const auto& generic = found->second;
                    for (std::size_t i = 0; i < list->items.size(); ++i) {
                        const auto& first = params->items[i];
                        const auto& other = list->items[i];
                        const auto symbol = [](const SpelledName& name) { return name.symbol; };
                        if (first.name.transform(symbol) != other.name.transform(symbol)
                            || first.category != other.category || first.pack != other.pack || first.defaults.size() != other.defaults.size()
                            || first.constraint.has_value() != other.constraint.has_value()
                            || (first.constraint && type(owner.first, *first.constraint) != type(block.file, *other.constraint))
                            || (!first.defaults.empty() && defaultArgument(*params, generic, generic.parameters, i)
                                != defaultArgument(*list, generic, generic.parameters, i))) {
                            mismatch();
                            break;
                        }
                    }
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
            for (const auto& [site, members] : index.members) {
                if (members.operators.empty()) continue;
                const DeclarationRef ref{site.first, DeclID{site.second}};
                if (const auto found = typeParameters.find(site); found != typeParameters.end()) {
                    const auto& syntax = syntaxOf(ref);
                    const auto* record = std::get_if<TypeDecl>(&syntax);
                    const auto& name = record ? record->name : std::get<EnumDecl>(syntax).name;
                    if (!name) continue;
                    auto shape = result.table[nominal(ref, *name)];
                    shape.parts = found->second.parameters;
                    checkMemberOperators(members.operators, result.table.intern(std::move(shape)));
                } else checkMemberOperators(members.operators, declarationType(ref));
            }
            for (const auto& [site, members] : traits) {
                const auto trait = declarationType({site.first, DeclID{site.second}});
                checkMemberOperators(members.operators, deferred, trait);
            }
            const auto implementationPatterns = genericImplementationPatterns();
            checkDuplicateImplementations(implementationPatterns);
            checkFunctionClosureOverlaps();
            // The identities of all implementations must be visible before a use
            // in a trait argument, alias or target type can test a constraint.
            collectingImplementations = false;
            concreteTypes.clear();
            validatePointerForwarding(implementationPatterns);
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
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, false);
            validateDefaults();
            for (const auto& [site, generic] : generics)
                checkGenericSignature(site.first, std::get<FunctionDecl>(ast(site.first).decls[site.second].syntax));
            for (const auto& [site, owner] : owners) {
                if (!typeParameters.contains(owner)) continue;
                if (const auto* method = std::get_if<FunctionDecl>(&ast(site.first).decls[site.second].syntax)) {
                    if (!generics.contains(site)) checkGenericSignature(site.first, *method);
                    checkIndependentRuntimeCondition({site.first, DeclID{site.second}}, method->condition, method->name);
                }
            }
            checkingRuntime = true;
            checkEndOperatorDeclarations();
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, true);
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.compilerStatements) expression(file, id);
            checkInterfaces();
            const auto implementationChecksBegin = result.diagnostics.size();
            const auto implementationDefinitions = checkImplementationDefinitions(implementationPatterns);
            const std::vector<Diagnostic> implementationDiagnostics(
                std::make_move_iterator(result.diagnostics.begin() + implementationChecksBegin), std::make_move_iterator(result.diagnostics.end()));
            result.diagnostics.resize(implementationChecksBegin);
            std::set<ID> inspected, visiting;
            for (const auto& [owner, members] : index.members) {
                const auto value = declarationType({owner.first, DeclID{owner.second}});
                if (value == deferred || value == error) continue;
                checkLayout(value, inspected, visiting);
            }
            std::size_t checkedInstances = 0;
            const auto checkPendingInstances = [&] {
                do {
                    for (auto owner : std::exchange(pendingIteratorImplementations, {})) checkConcreteImplementations(owner);
                    while (checkedInstances < result.instances.size()) checkInstance(checkedInstances++);
                    completePackedDispatch();
                } while (checkedInstances < result.instances.size() || !pendingIteratorImplementations.empty());
            };
            checkPendingInstances();
            for (std::size_t i = 0; i < result.table.size(); ++i) {
                if (checkpoint && i % 64 == 0) checkpoint();
                const ID id{i};
                if (concreteType(id)) {
                    if (const auto* members = membersOf(id); members && !members->operators.empty() && !result.table[id].parts.empty())
                        checkMemberOperators(members->operators, id);
                    const auto& shape = result.table[id];
                    if (shape.form == TypeForm::Trait && !shape.parts.empty()) {
                        const auto& operators = traits.at(*shape.declaration).operators;
                        if (!operators.empty()) checkMemberOperators(operators, traitSelf(id), id);
                    }
                    checkConcreteImplementations(id);
                }
                duplication(id);
                checkPendingInstances();
                const auto* m = membersOf(id);
                if (!m || result.table[id].parts.empty() || !concreteType(id)) continue;
                for (auto field : m->fields) {
                    if (!fieldBinding(field).initializer) continue;
                    const auto element = result.fieldTypes.find({id, field.file, field.declaration.index, field.declarator, field.fieldElement});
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
            for (std::size_t i = 0; i < result.table.size(); ++i) {
                if (checkpoint && i % 64 == 0) checkpoint();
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
                    if (record(ref->file, init).type.index <= inferred.index || hasValueLayoutHole(declarationType(*ref))) continue;
                    if (
                        !pendingConstant(ref->file, init)
                        && !std::ranges::any_of(
                            result.diagnostics,
                            [&](const auto& d) {
                                return d.severity == DiagnosticSeverity::Error && d.range.file == at.file && at.begin <= d.range.begin && d.range.end <= at.end;
                            }
                        )
                    ) failConstant(ref->file, init, {"type.global-initializer",
                        "A global initializer must be compile-time known or contain only permitted address constants.", at});
                }
            }
            checkUninstantiatedConstantUses();
            for (std::size_t i = 0; i < result.table.size(); ++i) {
                if (checkpoint && i % 64 == 0) checkpoint();
                const ID id{i};
                if (result.table[id].form == TypeForm::Function) {
                    auto closure = result.table[id];
                    closure.form = TypeForm::Closure;
                    result.table.intern(std::move(closure));
                }
                else if (result.table[id].form == TypeForm::Closure && cCompatible(id)) result.cClosures.insert(id);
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
            for (const auto& [type, members] : instantiatedMembers)
                result.expandedFields.emplace(type, members.fields);
            if (recordMemoryLayouts) for (std::size_t i = 0; i < result.table.size(); ++i) {
                const ID id{i};
                const auto& shape = result.table[id];
                if (shape.form != TypeForm::Nominal || !shape.declaration || !concreteType(id)) continue;
                const auto ref = declarationOf(id);
                const auto found = index.graph.blocks.find({ref.file, ref.declaration.index});
                if (found == index.graph.blocks.end()) continue;
                for (const auto block : found->second) {
                    const auto& syntax = syntaxOf(block);
                    const auto* record = std::get_if<TypeDecl>(&syntax);
                    const auto* enumeration = std::get_if<EnumDecl>(&syntax);
                    if (record && record->name) result.layoutTypes[record->name->at.source].insert(id);
                    if (enumeration && enumeration->name) result.layoutTypes[enumeration->name->at.source].insert(id);
                }
            }
            finishRequiredChecks();
            completeReflectionFacts();
            if (cursorBody) {
                recordCursorMethods();
                if (definitions && cursorBody->declaration) {
                    TypeChecker evaluation = *this;
                    std::vector<Diagnostic> ignored;
                    std::optional<std::pair<ID, ID>> implementation;
                    const auto member = *cursorBody->declaration;
                    for (const auto& pattern : implementationPatterns) {
                        if (pattern.declaration.file != member.file || result.table[pattern.trait].form != TypeForm::Trait) continue;
                        const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(pattern.declaration));
                        if (std::ranges::find(impl.body.members, member.declaration) == impl.body.members.end()) continue;
                        implementation = {pattern.target.signature, pattern.trait};
                        break;
                    }
                    evaluation.checkDefinitions(definitions, {}, ignored, implementation);
                }
                finishMissingTypeApplications();
                return std::move(result);
            }
            std::erase_if(result.diagnostics, [&](const Diagnostic& diagnostic) {
                return result.discarded(diagnostic.originalRange.value_or(diagnostic.range));
            });
            std::erase_if(result.diagnostics, [&](const Diagnostic& diagnostic) {
                return std::ranges::any_of(implementationDiagnostics, [&](const Diagnostic& definition) {
                    return diagnostic.range == definition.range && diagnostic.code == definition.code && diagnostic.message == definition.message;
                });
            });
            result.diagnostics.append_range(implementationDiagnostics);
            // These diagnostics describe the discarded range itself.
            for (auto& warning : discardedWarnings) result.diagnostics.push_back(std::move(warning));
            for (auto& [site, diagnostic] : defaultDiagnostics)
                result.diagnostics.push_back(std::move(diagnostic));
            if (checkpoint) checkpoint();
            TypeChecker definitionEvaluation(index, names, interner, maxInstantiationDepth, checkpoint);
            std::optional<TypeChecker> definitionTypeEvaluation;
            const auto reflectionEvaluation = [&]() -> TypeChecker& {
                if (!definitionTypeEvaluation) definitionTypeEvaluation.emplace(*this);
                return *definitionTypeEvaluation;
            };
            for (const auto& [site, pattern] : typeParameters) {
                const auto& members = index.members.at(site);
                if (members.duplications.empty()) continue;
                const auto ref = members.duplications.front();
                const auto& declaration = ast(ref.file).decls[ref.declaration.index];
                const auto& policy = std::get<DupDecl>(declaration.syntax);
                if (!policy.condition || circularDup.contains({ref.file, declaration.source.begin})) continue;
                auto& evaluation = reflectionEvaluation();
                const DeclarationRef primary{site.first, DeclID{site.second}};
                const auto& syntax = syntaxOf(primary);
                const auto* record = std::get_if<TypeDecl>(&syntax);
                const auto& name = record ? record->name : std::get<EnumDecl>(syntax).name;
                if (!name) continue;
                auto type = evaluation.result.table[evaluation.nominal(primary, *name)];
                type.parts = pattern.parameters;
                const auto owner = evaluation.result.table.intern(std::move(type));
                const auto before = evaluation.result.diagnostics.size();
                // Check the uninstantiated policy with symbolic arguments. The
                // same evaluator only reports cycles on branches it can reach.
                const auto previous = std::exchange(evaluation.checkingDefinitions, true);
                try {
                    std::erase_if(evaluation.result.duplication, [&](const auto& entry) { return !evaluation.concreteType(entry.first); });
                    evaluation.duplication(owner);
                } catch (const InstantiationLimit&) {
                    // A concrete instantiation owns evaluation limits.
                }
                evaluation.checkingDefinitions = previous;
                for (auto& issue : evaluation.result.diagnostics | std::views::drop(before))
                    if (issue.code == "own.dup-cycle") result.diagnostics.push_back(std::move(issue));
                evaluation.result.diagnostics.resize(before);
            }
            DefinitionDependencies definitionDependencies;
            std::set<Site> configurationConditions;
            GenericBodyChecks::check(index, names, interner, exposures, implementationDefinitions,
                [&](FileID file, ExprID id, bool independent) -> std::optional<bool> {
                    auto& checker = definitionTypeEvaluation ? *definitionTypeEvaluation : definitionEvaluation;
                    if (!independent && !definitionConditionInput(file, id, checker)) return {};
                    checker.prepareDefinitionEvaluation(file);
                    const auto before = checker.result.diagnostics.size();
                    std::optional<bool> value;
                    try {
                        const auto actual = checker.constantExpression(file, id, fixedType(deferred));
                        if (actual != error && checker.result.diagnostics.size() == before) {
                            value = checker.knownCondition(file, id);
                            if (value && checker.dependsOnConfiguration(file, id)) configurationConditions.emplace(file, id.index);
                        }
                    } catch (const InstantiationLimit&) {
                        // The concrete analysis reports limits when this expression is needed.
                    }
                    checker.result.diagnostics.resize(before);
                    return value;
                },
                [&](FileID file, ExprID id) -> std::optional<SelectedMatch> {
                    if (const auto& checked = record(file, id); checked.type != deferred) return checked.selectedMatch;
                    auto& checker = reflectionEvaluation();
                    const auto& match = std::get<MatchExpr>(ast(file).exprs[id.index].syntax);
                    const auto before = checker.result.diagnostics.size();
                    std::optional<SelectedMatch> selected;
                    try {
                        checker.record(file, id).selectedMatch.reset();
                        const auto source = checker.expression(file, match.scrutinee, fixedType(deferred), false, ExpressionUse::Consuming);
                        checker.matchType(file, id, match.body, fixedType(source), fixedType(deferred), true, match.label, match.scrutinee, nullptr, true);
                        selected = checker.record(file, id).selectedMatch;
                    } catch (const InstantiationLimit&) {
                        // The normal check owns diagnostics and instantiation limits.
                    }
                    checker.result.diagnostics.resize(before);
                    return selected;
                },
                [&](FileID file, ExprID id, const DefinitionRuntimeInputs& inputs) {
                    auto& checker = reflectionEvaluation();
                    const auto before = checker.result.diagnostics.size();
                    auto runtime = RuntimePresence::Possible;
                    try {
                        runtime = checker.runtimePresence(file, id, &inputs);
                    } catch (const InstantiationLimit&) {
                        // The concrete analysis reports limits when this expression is needed.
                    }
                    checker.result.diagnostics.resize(before);
                    return runtime;
                }, [&](FileID file, ExprID id, bool condition) {
                    auto& checker = reflectionEvaluation();
                    const auto before = checker.result.diagnostics.size();
                    auto runtime = condition ? RuntimePresence::Possible : RuntimePresence::None;
                    try {
                        runtime = checker.definitionRuntimeOperation(file, id, condition);
                    } catch (const InstantiationLimit&) {
                        // Only a concrete use can report a limit from this inquiry.
                    }
                    checker.result.diagnostics.resize(before);
                    return runtime;
                }, [&](SourceRange at) { return dependsOnParameter(at); },
                [&](FileID file, ExprID callee, const Arguments& args) {
                    return definitionArgumentTypes(file, callee, args, definitionEvaluation);
                },
                [&](FileID file, const Parameter& left, const Parameter& right) {
                    if (!definitionTypeEvaluation) definitionTypeEvaluation.emplace(*this);
                    return definitionTypeEvaluation->overlappingRuntimePacks(file, left, right);
                },
                [&](FileID file, TypeID written) -> std::optional<bool> {
                    if (dependsOnParameter(ast(file).types[written.index].source)) return {};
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
                [&](FileID file, ExprID id, std::optional<GenericBodyChecks::WrittenType> written) {
                    if (written && !dependsOnParameter(ast(written->file).types[written->id.index].source)) {
                        auto& checker = reflectionEvaluation();
                        const auto before = checker.result.diagnostics.size();
                        const auto expected = checker.type(written->file, written->id);
                        if (checker.concreteType(expected)) checker.expression(file, id, fixedType(expected));
                        auto added = checker.result.diagnostics | std::views::drop(before);
                        std::vector<Diagnostic> issues;
                        for (const auto& issue : added) if (issue.code == "type.mismatch") issues.push_back(issue);
                        checker.result.diagnostics.resize(before);
                        return issues;
                    }
                    if (!hasUnboundDefinitionOperands(file, id)) return std::vector<Diagnostic>{};
                    definitionEvaluation.prepareDefinitionEvaluation(file);
                    definitionEvaluation.expression(file, id);
                    auto issues = std::exchange(definitionEvaluation.result.diagnostics, {});
                    std::erase_if(issues, [](const Diagnostic& issue) {
                        return issue.code != "type.null-context" && issue.code != "type.initializer"
                            && issue.code != "type.binary-operator" && issue.code != "type.comparison";
                    });
                    return issues;
                }, [&](FileID file, ExprID condition) {
                    auto& checker = reflectionEvaluation();
                    const auto before = checker.result.diagnostics.size();
                    std::vector<Diagnostic> issues;
                    try {
                        const auto actual = checker.constantExpression(file, condition, fixedType(deferred));
                        checker.conditionType(file, condition, actual);
                        for (const auto& issue : checker.result.diagnostics | std::views::drop(before))
                            if (issue.code == "type.condition") issues.push_back(issue);
                    } catch (const InstantiationLimit&) {
                        // A concrete instantiation owns evaluation limits.
                    }
                    checker.result.diagnostics.resize(before);
                    return issues;
                }, [&](FileID file, TypeOrExpr id, const std::vector<SourceRange>& frames) {
                    auto& checker = reflectionEvaluation();
                    const auto before = checker.result.diagnostics.size();
                    checker.inspectDefinitionReflection(file, id, frames, 0);
                    std::vector<Diagnostic> issues;
                    for (const auto& issue : checker.result.diagnostics | std::views::drop(before))
                        if (issue.code == "type.pack-index" || issue.code == "type.argument-count" || issue.code == "type.pack-item")
                            issues.push_back(issue);
                    checker.result.diagnostics.resize(before);
                    return issues;
                }, [&](FileID file, const SpelledName& name, GenericBodyChecks::DefinitionBinding binding) {
                    reflectionEvaluation().definitionLocalBindings.emplace(Site{file, name.at.source.begin}, std::pair{name, binding});
                }, [&](FileID file, ExprID iterable) {
                    auto& checker = reflectionEvaluation();
                    const auto before = checker.result.diagnostics.size();
                    const auto iterations = checker.definitionPackIterations(file, iterable);
                    checker.result.diagnostics.resize(before);
                    return iterations;
                }, [&](SourceRange binding) { return typePackBinding(binding); }, result, definitionDependencies, configurationConditions, checkpoint);
            if (recordEditorActions && !result.requiredMethods.empty()) {
                std::multimap<Site, const GenericImplementation*> patterns;
                for (const auto& pattern : implementationPatterns)
                    patterns.emplace(Site{pattern.declaration.file, pattern.declaration.declaration.index}, &pattern);
                bool limited = false;
                for (auto& [at, missing] : result.requiredMethods) {
                    if (!missing.consistent || missing.methods.empty()) continue;
                    const auto [first, last] = patterns.equal_range({missing.implementation.file, missing.implementation.declaration.index});
                    for (auto it = first; it != last && missing.consistent; ++it) {
                        if (checkpoint) checkpoint();
                        try {
                            missing.consistent = !limited && reflectionEvaluation().independentRequiredSignatures(missing, *it->second);
                        } catch (const InstantiationLimit&) {
                            limited = true;
                            missing.consistent = false;
                        }
                    }
                }
            }
            if (definitions || !definitionDependencies.bodies.empty() || !parametricBindings.empty()) {
                TypeChecker evaluation = *this;
                std::vector<Diagnostic> independent;
                evaluation.checkDefinitions(definitions, definitionDependencies, independent);
                GenericBodyChecks::publishIndependent(std::move(independent), result.diagnostics);
            }
            if (!dependentShortNames.empty()) {
                std::set<SourceRange> reported;
                std::erase_if(result.diagnostics, [&](const Diagnostic& diagnostic) {
                    const auto at = diagnostic.originalRange.value_or(diagnostic.range);
                    return diagnostic.code == "type.unknown-name" && dependentShortNames.contains(at) && !reported.insert(at).second;
                });
            }
            std::set<SourceRange> invalidVoidStorage;
            for (const auto& diagnostic : result.diagnostics)
                if (diagnostic.code == "type.void-storage" || diagnostic.code == "type.iteration-type")
                    invalidVoidStorage.insert(diagnostic.originalRange.value_or(diagnostic.range));
            if (!invalidVoidStorage.empty())
                std::erase_if(result.diagnostics, [&](const Diagnostic& issue) {
                    return issue.code == "type.redundant-void-mutability" && invalidVoidStorage.contains(issue.range);
                });
            finishInstantiationPaths();
            finishMissingTypeApplications();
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

        inline void recordCursorMethods() {
            if (!cursorBody || (!cursorBody->member && !cursorBody->path)) return;
            auto owner = deferred;
            SourceRange at{};
            if (cursorBody->member) {
                const auto [file, expr] = *cursorBody->member;
                const auto& member = std::get<MemberExpr>(ast(file).exprs[expr.index].syntax);
                const TypedExpression* checked = &result.files.at(file).expressions[member.operand.index];
                for (const auto& instance : result.instances)
                    if (instance.source.file == file)
                        if (const auto it = instance.expressions.find(member.operand.index); it != instance.expressions.end())
                            if (it->second.type > inferred) checked = &it->second;
                owner = result.table.valueType(checked->type);
                if (member.dereference) {
                    if (result.table[owner].form != TypeForm::Pointer) return;
                    owner = result.table.valueType(result.table[owner].parts.front());
                }
                at = member.member.name->at.source;
            } else {
                const auto& path = *cursorBody->path;
                at = path.name;
                result.cursorPack = false;
                result.cursorHandle.reset();
                const auto* base = operandName(at.file, path.base);
                if (base && !base->expansion) {
                    if (base->target.kind == "pack") {
                        result.cursorPack = true;
                        return;
                    }
                    if (possibleFieldPack(base)) if (const auto* expr = std::get_if<ExprID>(&path.base)) {
                        const auto pack = memberPack(at.file, ungroup(at.file, *expr));
                        if (result.table[pack].form == TypeForm::Pack) {
                            result.cursorPack = true;
                            return;
                        }
                    }
                    if (const auto pack = reflectionPack(at.file, path.base); pack && pack->owner != error) {
                        result.cursorPack = true;
                        return;
                    }
                }
                if (const auto handle = readReflectionHandle(at.file, path.base, true); handle && handle->owner != error) {
                    result.cursorHandle = handle->kind;
                    return;
                }
                owner = result.table.valueType(typeArgument(at.file, path.base));
            }
            if (owner <= inferred) return;
            struct CursorConditions {
                bool& active;
                ~CursorConditions() { active = false; }
            } conditions{checkingCursorMethodCondition};
            checkingCursorMethodCondition = true;
            result.cursorMethods.clear();
            result.cursorNominalMethods.clear();
            const auto enabled = [&](DeclarationRef ref, ID trait) {
                const auto& method = std::get<FunctionDecl>(syntaxOf(ref));
                if (!method.condition) return true;
                const auto& params = method.comptimeParameters;
                if (!params) return methodEnabled(ref, owner, trait) == true;
                const auto pattern = methodPattern(ref);
                if (!pattern) return false;
                const auto answer = methodEnabled(ref, owner, trait, pattern->parameters);
                if (answer) return *answer;
                const auto condition = ast(ref.file).exprs[method.condition->expression.index].source;
                bool own = false, outer = false;
                for (const auto& use : names.at(ref.file).uses) {
                    if (!use.target.binding || use.range.begin < condition.begin || use.range.end > condition.end) continue;
                    const auto binding = *use.target.binding;
                    if (std::ranges::any_of(params->items, [&](const auto& p) { return p.name && p.name->at.source == binding; }))
                        own = true;
                    else if (auto value = global.bindings.find({binding.file, binding.begin}); value != global.bindings.end())
                        outer |= !concreteType(specializeMember(value->second, owner, trait));
                }
                return own && !outer;
            };
            if (const auto* members = membersOf(owner))
                for (const auto& [name, entry] : members->names)
                    if (const auto* ref = identityOf(entry); ref && entry.kind == "method" && enabled(*ref, deferred))
                        result.cursorNominalMethods.push_back(*ref);
            if (!cursorBody->member) return;
            const auto add = [&](const ImplementedTrait& impl) {
                const auto& members = traits.at(*result.table[impl.identity].declaration);
                for (const auto& [name, candidate] : members.names) {
                    const auto* ref = identityOf(candidate);
                    if (!ref || candidate.kind != "method" || !members.fieldVisible(name, at, interner)) continue;
                    const auto& method = std::get<FunctionDecl>(syntaxOf(*ref));
                    if (method.parameters.items.empty() || !method.parameters.items.front().receiver) continue;
                    if (!method.body && !impl.forwarded && !impl.methods.contains(name)) continue;
                    if (!enabled(*ref, impl.identity)) continue;
                    const auto item = std::pair{impl.trait, *ref};
                    if (std::ranges::find(result.cursorMethods, item) == result.cursorMethods.end()) result.cursorMethods.push_back(item);
                }
            };
            if (concreteType(owner)) {
                if (const auto* entries = implementationsFor(owner)) {
                    // Evaluating a declaration condition can index other specializations.
                    const auto applicable = *entries;
                    for (const auto& impl : applicable)
                        if (!impl.invalidForwardingForm && (impl.forwarded || implementationEnabled(impl.implementation, owner)))
                            add(impl);
                }
                return;
            }
            for (const auto& impl : genericImplementationPatterns()) {
                if (result.table[impl.trait].form != TypeForm::Trait
                    || rejectedImplementationDefinitions.contains({impl.declaration.file, impl.declaration.declaration.index})) continue;
                const auto& pattern = impl.target;
                std::vector<ID> args(pattern.parameters.size(), deferred);
                if (pattern.match(result.table, pattern.signature, owner, args, std::vector<bool>(args.size())) != GenericFunction::Match::Success
                    || std::ranges::find(args, deferred) != args.end() || substitute(pattern, pattern.signature, args) != owner) continue;
                if (impl.parameters) {
                    bool allowed = true;
                    for (std::size_t i = 0; i < args.size(); ++i) {
                        const auto& parameter = impl.parameters->items[i];
                        if (!parameter.constraint || concreteType(args[i])) continue;
                        const auto constraint = substitute(pattern, type(impl.declaration.file, *parameter.constraint), args);
                        const auto form = result.table[constraint].form;
                        if ((form == TypeForm::Trait || form == TypeForm::TraitCombination) && !cursorHasConstraint(args[i], constraint))
                            allowed = false;
                    }
                    ArgumentFailure ignored;
                    if (!allowed || !requirements(*impl.parameters, args, at, {}, {}, &ignored)) continue;
                }
                const auto& declaration = std::get<TraitImplementationDecl>(syntaxOf(impl.declaration));
                if (declaration.forwarding) continue;
                auto arguments = implementationArguments[owner];
                for (std::size_t i = 0; i < args.size(); ++i) implementationArguments[owner].insert_or_assign(pattern.parameters[i], args[i]);
                const auto trait = specializeType(owner, substitute(pattern, impl.trait, args));
                if (result.table[trait].form == TypeForm::Trait && (!declaration.condition
                    || evaluateCondition(impl.declaration, declaration.condition->expression, owner, {}, {}).value == true))
                    add(describeImplementation(impl.declaration, trait));
                implementationArguments[owner] = std::move(arguments);
            }
        }

    private:
        inline void finishInstantiationPaths() {
            const auto root = result.instances.size();
            std::vector<std::vector<const InstantiationEdge*>> outgoing(root + 1);
            for (const auto& edge : instantiationEdges)
                outgoing[edge.caller.value_or(root)].push_back(&edge);
            const auto sourceOrder = [&](const InstantiationEdge* edge) {
                const auto& callee = result.instances[edge->callee];
                return std::tuple{index.files.at(edge->site.file)->path, edge->site.begin, edge->site.end,
                    index.files.at(callee.source.file)->path, callee.source.begin};
            };
            for (auto& edges : outgoing) std::ranges::sort(edges, {}, sourceOrder);
            // Choose the shortest path from a non-instantiated caller. Source
            // order resolves competing paths at each level of the traversal.
            std::vector<std::size_t> queue{root};
            for (std::size_t i = 0; i < queue.size(); ++i) {
                if (checkpoint && i % 64 == 0) checkpoint();
                for (const auto* edge : outgoing[queue[i]]) {
                    auto& callee = result.instances[edge->callee];
                    if (!callee.instantiationPath.empty()) continue;
                    callee.instantiationPath.push_back(edge->site);
                    if (edge->caller) {
                        const auto& caller = result.instances[*edge->caller];
                        callee.instantiationPath.append_range(caller.instantiationPath);
                        callee.omittedInstantiations = caller.omittedInstantiations;
                    }
                    if (callee.instantiationPath.size() > 8) {
                        callee.instantiationPath.erase(callee.instantiationPath.begin() + 4);
                        ++callee.omittedInstantiations;
                    }
                    queue.push_back(edge->callee);
                }
            }
            for (auto& diagnostic : result.diagnostics) {
                if (!diagnostic.instantiation || *diagnostic.instantiation >= root) continue;
                const auto& instance = result.instances[*diagnostic.instantiation];
                instance.annotate(diagnostic, diagnostic.context);
            }
        }

        std::map<Site, std::pair<SpelledName, GenericBodyChecks::DefinitionBinding>> definitionLocalBindings;

        inline RuntimePresence definitionRuntimeOperation(FileID file, ExprID id, bool condition) {
            using Input = RuntimePresence;
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            const auto present = [](bool runtime) { return runtime ? Input::Always : Input::None; };
            if (condition) {
                if (std::holds_alternative<LiteralExpr>(syntax) || std::holds_alternative<ComparisonExpr>(syntax)
                    || std::holds_alternative<TraitQueryExpr>(syntax) || std::holds_alternative<TypeOperandExpr>(syntax)) return Input::None;
                if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                    const auto op = interner.text(binary->operation);
                    if (op == "&&" || op == "||") return Input::None;
                }
                if (const auto* prefix = std::get_if<PrefixExpr>(&syntax); prefix && interner.text(prefix->operation) == "!") return Input::None;
            }
            const auto actual = unevaluatedType(file, id);
            if (!concreteType(actual)) {
                const auto* name = condition && std::holds_alternative<NameExpr>(syntax) ? use(file, id) : nullptr;
                // The substituted type might supply its own condition operator.
                return name && name->target.status == NameStatus::Local && name->target.binding ? Input::Possible : Input::None;
            }
            if (condition) return present(ownOperator(actual, "if").has_value());
            const auto& checked = record(file, id);
            if (const auto* item = std::get_if<IndexExpr>(&syntax)) {
                const auto operand = result.table.valueType(record(file, item->operand).type);
                const auto form = result.table[operand].form;
                return present(checked.target || form == TypeForm::Slice || form == TypeForm::Pointer);
            }
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) {
                const auto* members = membersOf(record(file, member->operand).type);
                return present(members && members->enumeration && enumTag(*members) == result.table.primitive("void"));
            }
            if (std::holds_alternative<ConstructionExpr>(syntax)) {
                const auto* members = membersOf(actual);
                return present(members && !members->destructors.empty());
            }
            return present(checked.target || checked.equalityOperator);
        }

        inline GenericBodyChecks::PackIterations definitionPackIterations(FileID file, ExprID iterable) {
            if (const auto pack = reflectionPack(file, iterable))
                return {true, concreteType(pack->owner) ? std::optional{pack->length} : std::nullopt,
                    dependentVariantContext(pack->variantPattern)};
            const auto* member = std::get_if<MemberExpr>(&ast(file).exprs[iterable.index].syntax);
            if (!member || !possibleFieldPack(use(file, iterable))) return {};
            const auto pack = memberPack(file, iterable);
            if (result.table[pack].form == TypeForm::Pack) return {true, result.table[pack].parts.size()};
            return {pack == error || !concreteType(record(file, member->operand).type)};
        }

        inline void bindDefinitionLocal(Site site) {
            // Only the scratch checker records definition inputs. Resolve them
            // on demand so unrelated initializers never run during the walk.
            const auto binding = definitionLocalBindings.extract(site);
            if (binding.empty()) return;
            const auto& [name, source] = binding.mapped();
            if (global.bindings.contains(site)) return;
            const auto before = result.diagnostics.size();
            std::visit([&](const auto& input) {
                using Input = std::decay_t<decltype(input)>;
                const auto file = site.first;
                if constexpr (std::is_same_v<Input, GenericBodyChecks::ValueBinding>) bindDefinitionValue(site, input);
                else if constexpr (std::is_same_v<Input, GenericBodyChecks::IteratorBinding>) checkIterator(file, input.statement, *input.head);
                else if constexpr (std::is_same_v<Input, const ConditionHead*>) conditionHead(file, *input);
                else if constexpr (std::is_same_v<Input, GenericBodyChecks::PayloadBinding>) bindDefinitionPayload(file, name, input);
                else if constexpr (std::is_same_v<Input, const DestructuringStmt*>) destructuring(file, *input);
            }, source);
            result.diagnostics.resize(before);
        }

        inline void bindDefinitionValue(Site site, GenericBodyChecks::ValueBinding binding) {
            const auto file = site.first;
            const auto [written, initializer] = binding;
            const auto before = result.diagnostics.size();
            auto declared = type(file, written);
            const bool mut = writtenMutableType(file, written);
            auto value = deferred;
            if (initializer && (concreteType(declared) || declared == inferred)
                && !dependsOnParameter(operandRange(file, *initializer))) {
                if (runtimeInput(file, *initializer)) {
                    if (declared == inferred) declared = unevaluatedType(file, *initializer);
                } else {
                    const auto actual = constantExpression(file, *initializer, fixedType(result.table.valueType(declared)));
                    if (declared == inferred) declared = actual;
                    if (!mut && concreteType(actual) && result.diagnostics.size() == before) {
                        const auto known = knownValue(file, *initializer, declared);
                        value = known;
                    }
                }
            }
            if (concreteType(declared)) {
                global.bindings.emplace(site, bindingType(declared, mut));
                if (value != deferred) rememberBindingConstant({file, site.second, site.second}, value);
            }
        }

        inline void bindDefinitionPayload(FileID file, const SpelledName& name, GenericBodyChecks::PayloadBinding binding) {
            const auto scrutinee = unevaluatedType(file, binding.scrutinee);
            if (!concreteType(scrutinee)) return;
            const auto* members = membersOf(scrutinee);
            if (!members || !members->enumeration || !members->completeBody) return;
            const auto operand = ungroup(file, binding.variant);
            const auto* variant = use(file, operand);
            if (!variant || !variant->name) return;
            if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[operand.index].syntax)) {
                const auto owner = result.table.valueType(pathOwner(file, operand, *path));
                if (!matchesPathOwner(file, *path, owner, scrutinee, variant->range)) return;
            } else if (!std::holds_alternative<NameExpr>(ast(file).exprs[operand.index].syntax)) return;
            const auto member = members->names.find(*variant->name);
            if (member == members->names.end() || member->second.kind != "variant") return;
            const auto ref = *identityOf(member->second);
            if (const auto written = variantItem(ref).payload) {
                const Expected owner{scrutinee, expressionPattern(file, binding.scrutinee)};
                bind(name, memberTypes(owner, type(ref.file, *written)));
            }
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
            const auto source = finalExpression(file, stmt.initializer);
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
                else if (stmt.positional) {
                    const auto ref = members->fields[i];
                    element = ref.fieldElement ? fixedType(concreteField(owner.type, ref)) : memberTypes(owner, declarationType(ref));
                }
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
                bool reachesTarget = true;
                if (value) {
                    const auto typed = expression(file, *value, frame.expected.type == inferred ? fixedType(deferred) : frame.expected);
                    const auto actual = convertedType(file, *value, typed);
                    reachesTarget = result.table[actual].name != "^";
                    if (reachesTarget) {
                        auto& target = controls[n - 1];
                        target.value = target.value == deferred ? actual : commonResult(at, target.value, actual, frame.expected.type);
                        target.values.push_back(*value);
                    }
                }
                if (reachable && reachesTarget) {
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

        inline bool overlappingRuntimePacks(FileID file, const Parameter& left, const Parameter& right) {
            const auto diagnostics = result.diagnostics.size();
            bool same = false;
            try {
                auto a = result.table.valueType(runtimeParameterType(file, left));
                auto b = result.table.valueType(runtimeParameterType(file, right));
                if (a != b) {
                    std::map<ID, ID> checked;
                    a = canonicalDefinitionType(a, checked);
                    b = canonicalDefinitionType(b, checked);
                }
                same = a == b && a.index > inferred.index && (concreteType(a)
                    || (!hasTypeArgument(a, deferred) && !hasTypeArgument(a, error) && !hasTypeArgument(a, inferred)));
                if (!same) same = overlappingPackPatterns(a, b);
            } catch (const InstantiationLimit&) {
                // The declaration's own pass reports its instantiation limit.
            }
            const bool valid = result.diagnostics.size() == diagnostics;
            result.diagnostics.resize(diagnostics);
            return same && valid;
        }

        inline bool overlappingPackPatterns(ID left, ID right) {
            const auto& table = result.table;
            const auto freeType = [&](ID id) {
                return unconstrainedTypeParameters.contains(table[id].runtimePackSource.value_or(id));
            };
            const auto lengthWidth = [&](ID type) -> unsigned {
                const auto& shape = table[type];
                return shape.form == TypeForm::Primitive && shape.name.starts_with('u') ? TypeTable::width(shape.name) : 0;
            };
            const auto lengthParameterWidth = [&](ID id) -> unsigned {
                const auto& shape = table[id];
                return shape.form == TypeForm::ValueParameter ? lengthWidth(shape.parts.front()) : 0;
            };
            const auto supported = [&](this const auto& supported, ID id) -> bool {
                if (id.index <= inferred.index) return false;
                const auto& shape = table[id];
                if (shape.dependentExpression || shape.packPatternParameter || shape.form == TypeForm::PackElement
                    || (shape.form == TypeForm::Parameter && !freeType(id))
                    || (shape.lengthParameter && !lengthParameterWidth(*shape.lengthParameter))) return false;
                return std::ranges::all_of(shape.parts, [&](ID part) { return supported(part); })
                    && std::ranges::all_of(shape.captures, [&](ID part) { return supported(part); });
            };
            if (!supported(left) || !supported(right)) return false;
            struct Term {
                bool right;
                ID type;
                std::optional<std::uint64_t> length{};
                inline auto operator<=>(const Term&) const = default;
            };
            std::map<Term, Term> bindings;
            const auto lookup = [&](Term term) {
                for (;;) {
                    const auto bound = bindings.find(term);
                    if (bound == bindings.end()) return term;
                    term = bound->second;
                }
            };
            const auto occurs = [&](this const auto& occurs, Term variable, Term term) -> bool {
                term = lookup(term);
                if (term == variable) return true;
                if (term.length) return false;
                const auto& shape = table[term.type];
                const auto inside = [&](ID part) { return occurs(variable, {term.right, part}); };
                return (shape.lengthParameter && inside(*shape.lengthParameter))
                    || std::ranges::any_of(shape.parts, inside) || std::ranges::any_of(shape.captures, inside);
            };
            const auto lengthValue = [&](Term term) -> std::optional<std::uint64_t> {
                if (term.length) return term.length;
                const auto& shape = table[term.type];
                if (shape.form == TypeForm::ValueArgument && lengthWidth(shape.parts.front())) return shape.bits;
                return {};
            };
            const auto match = [&](this const auto& match, Term a, Term b, bool arrayLength = false) -> bool {
                const auto valueType = [&](Term term) -> std::optional<ID> {
                    const auto& shape = table[term.type];
                    if (shape.form == TypeForm::ValueParameter || shape.form == TypeForm::ValueArgument)
                        return shape.parts.front();
                    return {};
                };
                if (!arrayLength) {
                    const auto aType = valueType(a);
                    const auto bType = valueType(b);
                    if (aType.has_value() != bType.has_value()) return false;
                    if (aType && !match({a.right, *aType}, {b.right, *bType})) return false;
                }
                a = lookup(a);
                b = lookup(b);
                if (a == b) return true;
                const auto variable = [&](Term term) {
                    return !term.length && (freeType(term.type) || table[term.type].form == TypeForm::ValueParameter);
                };
                if (variable(a) || variable(b)) {
                    if (!variable(a)) std::swap(a, b);
                    if (occurs(a, b)) return false;
                    bindings.emplace(a, b);
                    return true;
                }
                if (arrayLength || a.length || b.length) {
                    const auto value = lengthValue(a);
                    return value && value == lengthValue(b);
                }
                const auto& from = table[a.type];
                const auto& to = table[b.type];
                if (from.form != to.form || from.name != to.name || from.declaration != to.declaration
                    || from.transfers != to.transfers || from.parts.size() != to.parts.size()
                    || from.captures.size() != to.captures.size()) return false;
                if (from.form == TypeForm::ValueArgument) {
                    const auto value = lengthValue(a);
                    return a.type == b.type || (value && value == lengthValue(b));
                }
                if (from.form == TypeForm::Array
                    && !match({a.right, from.lengthParameter.value_or(deferred), from.length},
                              {b.right, to.lengthParameter.value_or(deferred), to.length}, true)) return false;
                for (std::size_t i = 0; i < from.parts.size(); ++i)
                    if (!match({a.right, from.parts[i]}, {b.right, to.parts[i]})) return false;
                for (std::size_t i = 0; i < from.captures.size(); ++i)
                    if (!match({a.right, from.captures[i]}, {b.right, to.captures[i]})) return false;
                return true;
            };
            if (!match({false, left}, {true, right})) return false;
            for (const auto& [variable, target] : bindings) {
                const auto width = lengthParameterWidth(variable.type);
                const auto value = lengthValue(lookup(target));
                if (width && width < 64 && value && (*value >> width)) return false;
            }
            return true;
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
            if (!ref && entry->target.binding && entry->target.status == NameStatus::Local) {
                const auto value = evaluation.bindingValue(*entry);
                return value != deferred && evaluation.result.table[value].bits.has_value();
            }
            if (!ref) return false;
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
            const bool configured = known && dependsOnConfiguration(file, head.condition);
            if (!configured && known == false) warnDiscarded(file, yes, false);
            if (!configured && known == true && no) warnDiscarded(file, *no, true);
            return {known, false, configured};
        }

        inline void conditionHead(FileID file, const ConditionHead& head) {
            const auto source = constantExpression(file, head.condition, fixedType(deferred));
            if (!head.type) { condition(file, head.condition, source); return; }
            const auto declared = type(file, *head.type);
            if (invalidAutoTypes.contains({file, head.type->index})) {
                bind(head.name, fixedType(error));
                return;
            }
            checkVoidStorage(file, *head.type, declared, "variable", false,
                "Use `match` to test whether the value represents success or failure.");
            const auto want = result.table.valueType(declared);
            if (result.table[source].name == "^") {
                bind(head.name, bindingType(fixedType(want == inferred ? source : declared), writtenMutableType(file, *head.type)));
                return;
            }
            std::vector<DeclarationRef> failures;
            auto pattern = expressionPattern(file, head.condition);
            const auto operand = ungroup(file, head.condition);
            if (source.index > inferred.index && readRecord(file, operand).builtin == "iterator-resume") {
                const auto& call = std::get<CallExpr>(ast(file).exprs[operand.index].syntax);
                const auto& iterator = result.table[expressionPattern(file, call.callee)];
                if (iterator.form == TypeForm::Iterator) {
                    auto step = result.table[source];
                    step.parts = iterator.parts;
                    pattern = result.table.intern(std::move(step));
                }
            }
            const auto success = successType(head.at.source, {source, pattern}, failures);
            if (voidType(success.type) && voidType(success.pattern) && want == inferred) {
                fail(head.at.source, "type.unwrap-binding", "This success variant has no payload to bind.");
            }
            else if (!result.table.accepts(want, success.type, false)) fail(head.at.source, "type.unwrap-binding", "The success value does not match the declared binding type.");
            record(file, head.condition).unwrapBindingPayload = success.type;
            const auto binding = want == inferred ? success : Expected{declared, writtenPattern(file, *head.type, declared)};
            bind(head.name, bindingType(binding, writtenMutableType(file, *head.type)));
            rememberStorageBinding(head.name, want == inferred ? TypeOrExpr{head.condition} : TypeOrExpr{*head.type});
        }

        inline ID checkIterator(FileID file, StmtID id, const IteratorFor& head) {
            const bool mut = head.type && writtenMutableType(file, *head.type);
            const auto binding = head.type ? type(file, *head.type) : inferred;
            if (head.type && invalidAutoTypes.contains({file, head.type->index})) {
                bind(head.name, fixedType(error));
                statementRecord(file, id).iterator = error;
                return error;
            }
            const auto bound = result.table.valueType(binding);
            const auto iterable = ungroup(file, head.iterable);
            const auto& syntax = ast(file).exprs[iterable.index].syntax;
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax); prefix && interner.text(prefix->operation) == "~") {
                expression(file, prefix->operand);
                statementRecord(file, id).iterator = error;
                return fail(ast(file).stmts[id.index].source, "own.loop-void", "A loop cannot consume its iterable.");
            }
            const auto* range = std::get_if<RangeExpr>(&syntax);
            auto source = deferred;
            if (range && range->first && range->last) {
                const auto hint = bound != inferred ? bound : deferred;
                if (head.name && hint == deferred && literals(file).matches(*range->first) && literals(file).matches(*range->last))
                    fail(ast(file).stmts[id.index].source, "type.iteration-type", "Give the loop variable a type to determine the range bounds.");
                const auto form = range->inclusive ? TypeForm::InclusiveRange : TypeForm::Range;
                source = expression(file, head.iterable, fixedType(hint == deferred ? deferred : result.table.wrap(form, hint)));
            } else source = expression(file, head.iterable);
            const auto iteration = iteratorType(file, head.iterable, source, mut);
            requireType(file, head.iterable, iteration, RequiredOperation::Iteration, iteration == error);
            loopBinding(file, id, head, source, iteration, binding, mut);
            return iteration;
        }

        inline std::optional<bool> packLoop(FileID file, StmtID id, const ForStmt& loop, const IteratorFor& head, ID returns) {
            if (head.type && invalidAutoTypes.contains({file, head.type->index})) return {};
            auto iterable = ungroup(file, head.iterable);
            const auto& syntax = ast(file).exprs[iterable.index].syntax;
            const auto* postfix = std::get_if<PostfixExpr>(&syntax);
            const auto* prefix = std::get_if<PrefixExpr>(&syntax);
            const bool grant = postfix && interner.text(postfix->operation) == "!";
            const bool consume = prefix && interner.text(prefix->operation) == "~";
            if (grant) iterable = ungroup(file, postfix->operand);
            if (consume) iterable = ungroup(file, prefix->operand);
            const auto* name = use(file, iterable);
            const auto reflected = name && !name->expansion && name->target.kind == "reflection-pack"
                ? reflectionPack(file, iterable) : std::nullopt;
            if (reflected && reflected->owner.index <= inferred.index) {
                if (head.name && reflected->owner != error) if (const auto kind = reflectionPackKind(interner.text(*name->name)))
                    recordReflectionHandle(head.name->at.source, {*kind, deferred, 0, head.name->at.source, operandRange(file, iterable)});
                return true;
            }
            const bool field = possibleFieldPack(name) && !name->expansion;
            if (!field && !reflected && (!name || name->target.kind != "pack" || !name->target.binding)) return {};
            const auto pack = field ? memberPack(file, iterable) : packBinding(name);
            if (field && pack == error) return true;
            if (field && pack == deferred) return {};
            if (!reflected && result.table[pack].form != TypeForm::Pack) {
                if (selectedPackElement(*name)) return {};
                if (checkingDefinitions && !field && packParameters.contains(pack)) {
                    auto saved = local;
                    const auto operandExitsBefore = operandExits.size();
                    const auto returned = mayReturn;
                    bind(head.name, fixedType(pack));
                    controls.push_back({ControlKind::Loop, loop.label, {id}});
                    statement(file, loop.body, returns);
                    controls.pop_back();
                    local = std::move(saved);
                    mayReturn = returned;
                    operandExits.resize(operandExitsBefore);
                }
                return true;
            }
            const auto at = ast(file).stmts[id.index].source;
            const bool runtime = field || (!reflected && runtimePackBindings.contains({name->target.binding->file, name->target.binding->begin}));
            const auto& elements = result.table[pack].parts;
            const auto count = reflected ? reflected->length : elements.size();
            const auto pattern = runtime && !field ? bindingPattern(name, pack) : pack;
            const bool mut = head.type && writtenMutableType(file, *head.type);
            // On an invalid pack loop, do not lower the whole pack as an ordinary iterator.
            if (field) statementRecord(file, id).packIterations = 0;
            if (field && grant && !mutableStorage(file, iterable)) {
                fail(head.at.source, "type.pack-iteration", "A mutable view requires mutable access to the field pack.");
                return true;
            }
            if (reflected && (head.category || grant || (head.type && type(file, *head.type) != inferred))) {
                fail(head.at.source, "type.pack-iteration", "A reflection pack requires an inferred compile-time value binding.");
                return true;
            }
            if (consume || (mut && (!runtime || !grant))) {
                fail(head.at.source, "type.pack-iteration", consume ? "A loop cannot consume a parameter pack."
                    : runtime ? "A mutable view requires mutable access to the pack." : "A compile-time loop variable cannot be mutable.");
                return true;
            }
            auto& checked = statementRecord(file, id);
            checked.packIterations = count;
            checked.runtimePack = runtime;
            if (!current) fileExpansionEnds[{file, at.begin}] = at.end;
            const auto want = head.type ? result.table.valueType(type(file, *head.type)) : deferred;
            controls.push_back({ControlKind::Loop, loop.label, {id}});
            bool reachesNext = true;
            const bool entry = reachable;
            for (std::size_t i = 0; i < count; ++i) {
                auto frame = expansionContext();
                frame.path.emplace_back(at.begin, i);
                const auto element = reflected ? deferred : elements[i];
                auto savedScope = local;
                reachable = entry && reachesNext;
                const bool end = inExpansion(frame, [&] {
                    if (runtime) {
                        if (mut && !field && result.table[element].form != TypeForm::Mutable)
                            fail(head.at.source, "type.pack-iteration", "This pack does not provide mutable views.");
                        if (!result.table.accepts(want, element, true)) fail(head.at.source, "type.pack-iteration", "This pack element does not have the declared loop variable type.");
                    }
                    if (reflected && head.name) {
                        const Site site{file, head.name->at.source.begin};
                        auto handle = (*reflected)[i];
                        handle.binding = head.name->at.source;
                        handle.origin = operandRange(file, iterable);
                        recordReflectionHandle(*handle.binding, handle);
                        loopHandles.emplace(site, handle);
                        const auto end = statement(file, loop.body, returns);
                        loopHandles.erase(site);
                        return end;
                    }
                    const auto& patterns = result.table[pattern].parts;
                    const auto written = i < patterns.size() ? patterns[i] : element;
                    bind(head.name, runtime ? bindingType({element, written}, mut) : fixedType(element));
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

        inline bool statement(FileID file, StmtID id, ID returns, bool* specializedExit = nullptr, bool* configurationExit = nullptr) {
            const bool entry = reachable;
            bool specialized = false;
            bool configured = false;
            const auto firstDiagnostic = result.diagnostics.size();
            const bool normal = checkStatement(file, id, returns, specialized, configured);
            markDefinitionOperation(firstDiagnostic, ast(file).stmts[id.index].source);
            auto& checked = statementRecord(file, id);
            checked.type = result.table.primitive(normal ? "void" : "^");
            checked.reachable = entry;
            if (specializedExit) *specializedExit = !normal && specialized;
            if (configurationExit) *configurationExit = !normal && configured;
            return normal;
        }

        inline bool canFallThrough(FileID file, StmtID id) const {
            const auto& syntax = ast(file).stmts[id.index].syntax;
            if (const auto* block = std::get_if<BlockStmt>(&syntax))
                return std::ranges::all_of(block->statements, [&](auto child) { return canFallThrough(file, child); });
            if (const auto* branch = std::get_if<IfStmt>(&syntax))
                return !branch->otherwise || canFallThrough(file, branch->thenBranch) || canFallThrough(file, *branch->otherwise);
            return !std::holds_alternative<ReturnStmt>(syntax) && !std::holds_alternative<BreakStmt>(syntax)
                && !std::holds_alternative<ContinueStmt>(syntax);
        }

        inline bool configurationCanChangeExit(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            const auto canReachEnd = [&](BodySyntax body) {
                const auto* statement = std::get_if<StmtID>(&body);
                return !statement || canFallThrough(file, *statement);
            };
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                const auto known = readRecord(file, branch->head.condition).compileTimeBranch;
                return known && canReachEnd(*known ? branch->otherwise : branch->thenBranch)
                    && dependsOnConfiguration(file, branch->head.condition);
            }
            if (const auto* match = std::get_if<MatchExpr>(&syntax)) {
                const auto selected = readRecord(file, id).selectedMatch;
                if (!selected || selected->arm >= match->body.arms.size() || !dependsOnConfiguration(file, match->scrutinee)) return false;
                const auto* taken = &match->body.arms[selected->arm];
                return std::ranges::any_of(match->body.arms, [&](const auto& arm) { return &arm != taken && canReachEnd(arm.body); });
            }
            return false;
        }

        inline bool checkStatement(FileID file, StmtID id, ID returns, bool& specialized, bool& configured) {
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
                        if (last.end > first.begin && unreachableWarnings.emplace(file, first.begin).second) {
                            const SourceRange range{file, first.begin, last.end};
                            if (configured) {
                                if (!current) result.configurationUnreachable[file].push_back(range);
                            } else result.diagnostics.push_back({"flow.unreachable", "Unreachable code.", range, {}, DiagnosticSeverity::Warning});
                        }
                        warn = false;
                    }
                    bool depends = false;
                    bool onConfiguration = false;
                    if (!statement(file, item, returns, &depends, &onConfiguration)) {
                        if (normal) configured = onConfiguration;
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
                        if (result.table[record(file, item.initializer).type].name == "^") {
                            configured = configurationCanChangeExit(file, item.initializer);
                            return false;
                        }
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
                    const auto value = finalExpression(file, *suspend->value, *yielding);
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
                    const auto type = finalExpression(file, *ret->value, returns == error ? unboundOperand() : Expected{returns, returnPattern});
                    if (reachable && result.table[type].name != "^") mayReturn = true;
                }
                else if (returns != deferred && returns != error && result.table[returns].name != "void")
                    fail(node.source, "type.return-value", "A return value of type " + diagnosticCode(result.table.spelling(returns)) + " is required.");
                else if (reachable) mayReturn = true;
                return false;
            }
            else if (const auto* body = std::get_if<ExpressionBodyStmt>(&syntax)) {
                const auto type = finalExpression(file, body->expression, returns == error ? unboundOperand() : Expected{returns, returnPattern});
                if (reachable && result.table[type].name != "^") mayReturn = true;
                return false;
            }
            else if (const auto* stmt = std::get_if<ExpressionStmt>(&syntax)) {
                const bool normal = result.table[finalExpression(file, stmt->expression, fixedType(deferred), false, ExpressionUse::Discarded)].name != "^";
                configured = !normal && configurationCanChangeExit(file, stmt->expression);
                return normal;
            }
            else if (const auto* stmt = std::get_if<ExpansionStmt>(&syntax)) {
                if (index.files.at(file)->hasError(node.source, false) || !names.at(file).expansionUses.contains(node.source.begin))
                    return true;
                const auto pattern = ungroup(file, stmt->pattern);
                const auto* selection = use(file, pattern);
                if (selection && selection->expansion && selection->expansion->begin == node.source.begin
                    && (selection->target.kind == "pack" || possibleFieldPack(selection))) {
                    fail(ast(file).exprs[stmt->pattern.index].source, "type.discarded-place",
                        "A place by itself has no effect here.", "Write `...(~args);` to destroy the pack elements.");
                    return true;
                }
                const auto frames = expand(node.source);
                if (!frames) return true;
                statementRecord(file, id).packIterations = frames->size();
                for (const auto& frame : *frames) {
                    const auto type = inExpansion(frame, [&] {
                        return finalExpression(file, stmt->pattern, fixedType(deferred), false, ExpressionUse::Discarded);
                    });
                    if (result.table[type].name == "^") {
                        specialized = true;
                        return false;
                    }
                }
            }
            else if (const auto* branch = std::get_if<IfStmt>(&syntax)) {
                const auto [known, pending, byConfiguration] = chooseBranch(file, node.source, branch->head, branch->thenBranch, branch->otherwise);
                if (pending) return false;
                controls.push_back({ControlKind::Statement, branch->label, {id}});
                bool yesDepends = false, noDepends = false, yesConfigured = false, noConfigured = false;
                const bool yes = (!known || *known) && statement(file, branch->thenBranch, returns, &yesDepends, &yesConfigured);
                const auto saved = runtimeElseIf;
                if (!known && branch->otherwise) runtimeElseIf = Site{file, bodyRange(file, *branch->otherwise).begin};
                const bool no = (!known || !*known) && (!branch->otherwise || statement(file, *branch->otherwise, returns, &noDepends, &noConfigured));
                runtimeElseIf = saved;
                const bool exits = controls.back().exits;
                controls.pop_back();
                // A fallback after a compile-time guard can still run for a
                // different type or trait implementation. A literal is invariant.
                specialized = yesDepends || noDepends;
                configured = yesConfigured || noConfigured;
                if (byConfiguration && !yes && !no && !exits) {
                    const auto other = *known ? branch->otherwise : std::optional{branch->thenBranch};
                    configured |= !other || canFallThrough(file, *other);
                }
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
                const auto loopCondition = [&](ExprID condition, std::optional<std::uint64_t> bits) {
                    if (!enters || !bits) return;
                    if (dependsOnConfiguration(file, condition)) {
                        configured = *bits != 0;
                        if (!*bits && entry && !current) result.configurationUnreachable[file].push_back(bodyRange(file, loop->body));
                    } else if (!*bits) warnDiscarded(file, loop->body, false);
                };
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
                                else enters = result.table[finalExpression(file, init, fixedType(deferred), false, ExpressionUse::Discarded)].name != "^";
                            },
                            *c->initializer
                        );
                        const auto value = expression(file, c->condition);
                        condition(file, c->condition, value);
                        enters &= result.table[value].name != "^";
                        const auto bits = result.table[value].name == "bool" ? record(file, c->condition).constantBits : std::nullopt;
                        loopCondition(c->condition, bits);
                        canFinish = enters && (!bits || !*bits);
                        enters &= !bits || *bits;
                        reachable = entry && enters;
                        if (c->step) finalExpression(file, *c->step, fixedType(deferred), false, ExpressionUse::Discarded);
                    }
                    else if (const auto* head = std::get_if<ConditionHead>(&*loop->head)) {
                        conditionHead(file, *head);
                        const auto value = record(file, head->condition).type;
                        const auto bits = !head->type && result.table[value].name == "bool"
                            ? record(file, head->condition).constantBits : std::nullopt;
                        enters = result.table[value].name != "^";
                        loopCondition(head->condition, bits);
                        canFinish = enters && bits != true;
                        enters &= bits != false;
                    }
                    else if (const auto* iterator = std::get_if<IteratorFor>(&*loop->head)) {
                        const auto iter = checkIterator(file, id, *iterator);
                        if (result.table[iter].form == TypeForm::Iterator) canFinish = result.table[result.table[iter].parts.back()].name != "^";
                        else if (result.table[iter].name == "^") enters = canFinish = false;
                    }
                    else if (const auto* range = std::get_if<RangeFor>(&*loop->head)) {
                        const auto source = expression(file, range->range);
                        const auto iter = iteratorType(file, range->range, source, false);
                        statementRecord(file, id).iterator = requireType(file, range->range, iter, RequiredOperation::Iteration, iter == error);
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
            if (output && !parts.empty() && !checkObjectSize(parts.front(), ast(file).types[output->index].source)) return;
            if (output && !parts.empty()) requireType(file, *output, parts.front(), RequiredOperation::Signature, parts.front() == error);
            const auto selectsElements = [&](const Parameter& param) {
                return param.pack && names.at(file).expansionUses.contains(param.at.source.begin);
            };
            for (const auto& param : fn.parameters.items)
                if (param.type && !selectsElements(param) && !validateSpecializedAlias(file, *param.type)) return;
            const bool packed = current && runtimePacks(fn.parameters);
            if constexpr (std::is_same_v<Callable, FunctionDecl>) {
                if (packed && fn.comptimeParameters && std::ranges::any_of(fn.comptimeParameters->items, [&](const auto& parameter) {
                    return parameter.pack && parameter.name && !global.bindings.contains({file, parameter.name->at.source.begin});
                })) methodPattern({file, current->declaration});
            }
            const auto checkParameterDefault = [&](ExprID value, Expected expected) {
                const auto checked = checkDefault(file, value, expected);
                if (current && checked.index > inferred.index) current->parameterDefaults.insert_or_assign(value.index, checked);
            };
            for (std::size_t i = 0; i < fn.parameters.items.size(); ++i) {
                const auto& param = fn.parameters.items[i];
                const bool mut = mutableParameter(file, param);
                std::vector<ID> elements;
                if (packed) {
                    for (std::size_t j = 0; j < current->parameterSlots.size(); ++j)
                        if (current->parameterSlots[j] == i) elements.push_back(bindingType(parts[j + 1], mut));
                }
                else if (i + 1 < parts.size()) elements.push_back(bindingType(parts[i + 1], mut));
                if (!param.receiver && std::ranges::any_of(elements, [&](ID type) { return !checkObjectSize(type, param.at.source); })) return;
                if (param.pack) {
                    if (param.name) runtimePackBindings.emplace(file, param.name->at.source.begin);
                    auto patterns = elements;
                    if (param.type) {
                        for (std::size_t j = 0; j < patterns.size(); ++j) {
                            if (selectsElements(param)) {
                                auto frame = expansionContext();
                                frame.path.emplace_back(param.at.source.begin, j);
                                if (!inExpansion(frame, [&] {
                                    if (!validateSpecializedAlias(file, *param.type)) return false;
                                    requireType(file, *param.type, elements[j], RequiredOperation::Signature, elements[j] == error);
                                    patterns[j] = writtenPattern(file, *param.type, elements[j]);
                                    return true;
                                })) return;
                            } else patterns[j] = writtenPattern(file, *param.type, elements[j]);
                        }
                    }
                    const auto pack = result.table.pack(std::move(elements));
                    Expected packedBinding{pack, result.table.pack(std::move(patterns))};
                    packedBinding.writableBinding = mut;
                    bind(param.name, packedBinding);
                    if (packed && !param.defaults.empty()) {
                        std::size_t element = 0;
                        for (std::size_t j = 0; j < current->parameterSlots.size(); ++j) {
                            if (current->parameterSlots[j] != i) continue;
                            if (element < param.defaults.size())
                                checkParameterDefault(param.defaults[element], fixedType(result.table.valueType(parts[j + 1])));
                            ++element;
                        }
                    }
                    continue;
                }
                if (elements.size() != 1) continue;
                const auto binding = elements.front();
                if (param.type) checkVoidStorage(file, *param.type, binding, "parameter");
                if (param.type) requireType(file, *param.type, binding, RequiredOperation::Signature, binding == error);
                const auto pattern = param.type ? writtenPattern(file, *param.type, binding) : selfPattern(binding);
                bind(param.name, bindingType({binding, pattern}, mut));
                if (param.type) rememberStorageBinding(param.name, *param.type);
                for (auto value : param.defaults) checkParameterDefault(value, {binding, pattern});
            }
            if (fn.body) {
                const auto pattern = output ? writtenPattern(file, *output, parts.front()) : parts.front();
                const auto generator = [&] {
                    if constexpr (std::is_same_v<Callable, FunctionDecl>)
                        return generatorType(file, *fn.body, {parts.front(), pattern}, fn.parameters, fn.contracts);
                    else return generatorType(file, *fn.body, {parts.front(), pattern}, fn.parameters);
                }();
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