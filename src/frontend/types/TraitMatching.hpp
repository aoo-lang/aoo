#pragma once

#include "syntax/lexer.hpp"
#include "TypeExpressions.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct TraitMatching : TypeExpressions<TypeChecker> {
        using TypeExpressions<TypeChecker>::TypeExpressions;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        std::map<ID, std::vector<DeclarationRef>> functionImplementations;

        inline std::optional<ID> closureFunction(ID owner) {
            if (functionImplementations.empty()) return {};
            const auto& shape = result.table[result.table.valueType(owner)];
            if (shape.form != TypeForm::Closure) return {};
            return result.table.find({TypeForm::Function, {}, shape.parts, shape.transfers});
        }

        inline bool mayHaveTraitMembers(ID owner) {
            const auto* members = membersOf(owner);
            if (members) {
                // The declaration of a parametric enum is open, but the payloads
                // of a concrete instance with a complete body are known.
                if (!members->complete && !(members->enumeration && members->completeBody && concreteType(owner))) return true;
                for (auto ref : members->blocks) {
                    const auto& decl = ast(ref.file).decls[ref.declaration.index].syntax;
                    const auto* type = std::get_if<TypeDecl>(&decl);
                    const auto& body = type ? type->body.members : std::get<EnumDecl>(decl).body.members;
                    for (auto child : body) {
                        if (const auto* wrapper = std::get_if<MemberDecl>(&ast(ref.file).decls[child.index].syntax)) child = wrapper->declaration;
                        if (std::holds_alternative<TraitImplementationDecl>(ast(ref.file).decls[child.index].syntax)) return true;
                    }
                }
            }
            if (constructedImplementations.contains(result.table[result.table.valueType(owner)].form)) return true;
            if (const auto function = closureFunction(owner); function && functionImplementations.contains(*function)) return true;
            for (const auto& module : index.graph.modules) for (auto ref : module.implementations) {
                const auto& impl = std::get<TraitImplementationDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                if (impl.target && type(ref.file, *impl.target) == owner) return true;
            }
            return false;
        }

        inline bool deduciblePattern(const GenericFunction& pattern) {
            const auto contains = [&](this const auto& self, ID shape, ID parameter) -> bool {
                const auto& type = result.table[shape];
                if (type.form == TypeForm::ValueExpression || (type.form == TypeForm::DependentType && !type.dependentExpression->callableForm)) return false;
                return shape == parameter || type.lengthParameter == parameter || result.table.identityPackExpansion(shape) == parameter
                    || std::ranges::any_of(type.parts, [&](ID part) { return self(part, parameter); });
            };
            return std::ranges::all_of(pattern.parameters, [&](ID parameter) { return contains(pattern.signature, parameter); });
        }

        inline bool deducibleImplementation(const GenericFunction& pattern, SourceRange at) {
            if (deduciblePattern(pattern)) return true;
            fail(at, "type.trait-target-parameter", "Each compile-time parameter of an implementation must be deducible from its target type.");
            return false;
        }

        inline bool collectConstructedImplementation(DeclarationRef ref, TypeID target) {
            const auto file = ref.file;
            const auto& root = ast(file).types[target.index];
            ComptimeParameterList parameters{{root.source, root.origin}, {}, {}};
            bool valid = true;
            const auto collect = [&](const ComptimeParameter& parameter, bool permitted, bool length = false, bool named = false) {
                parameters.items.push_back(parameter);
                if (!permitted || (parameter.pack && !named) || !parameter.defaults.empty()) {
                    fail(parameter.at.source, "type.trait-target-parameter", "A parameter cannot be declared in this position of an implemented type.");
                    valid = false;
                }
                else if (!named && (length ? !parameter.constraint || type(file, *parameter.constraint) != result.table.primitive("usize")
                         : !parameter.category || interner.text(*parameter.category) != "type")) {
                    fail(parameter.at.source, "type.trait-target-parameter", length
                        ? "Declare a parameter for the length of an implemented array with `usize`."
                        : "Declare a parameter for a constructed type component with `type`.");
                    valid = false;
                }
            };
            const auto walk = [&](auto&& self, TypeOrExpr operand, bool permitted, bool component) -> void {
                if (const auto* arguments = typeArguments(file, operand)) for (const auto& item : arguments->items) {
                    if (const auto* parameter = std::get_if<ComptimeParameter>(&item)) collect(*parameter, permitted, false, true);
                    else if (const auto& arg = std::get<ComptimeArgument>(item); arg.value) self(self, *arg.value, permitted, false);
                }
                if (const auto* expr = std::get_if<ExprID>(&operand)) {
                    const auto& syntax = ast(file).exprs[expr->index].syntax;
                    if (const auto* type = std::get_if<TypeOperandExpr>(&syntax)) self(self, type->type, permitted, component);
                    else if (const auto* group = std::get_if<GroupExpr>(&syntax)) self(self, group->expression, permitted, component);
                    else if (const auto* path = std::get_if<PathExpr>(&syntax)) self(self, path->base, permitted, false);
                    return;
                }
                const auto* id = std::get_if<TypeID>(&operand);
                const auto& syntax = ast(file).types[id->index].syntax;
                if (const auto* parameter = std::get_if<ImplementationParameterType>(&syntax)) collect(parameter->parameter, permitted && component);
                else if (const auto* group = std::get_if<GroupType>(&syntax)) self(self, group->type, permitted, component);
                else if (const auto* path = std::get_if<PathType>(&syntax)) self(self, path->base, permitted, false);
                else if (const auto* qual = std::get_if<QualifierType>(&syntax)) {
                    const auto op = interner.text(qual->qualifier);
                    self(self, qual->type, permitted, op == "*" || (op == "!" && component));
                }
                else if (const auto* slice = std::get_if<SliceType>(&syntax)) self(self, slice->element, permitted, true);
                else if (const auto* array = std::get_if<ArrayType>(&syntax)) {
                    self(self, array->element, permitted, true);
                    if (array->lengthParameter) collect(*array->lengthParameter, permitted, true);
                }
                else if (const auto* iterator = std::get_if<IteratorType>(&syntax)) {
                    self(self, iterator->yielded, permitted, true);
                    self(self, iterator->returned, permitted, true);
                }
                else if (const auto* range = std::get_if<RangeType>(&syntax)) {
                    self(self, range->first, false, false);
                    self(self, range->last, false, false);
                }
                else if (const auto* callable = std::get_if<FunctionType>(&syntax)) {
                    self(self, callable->result, false, false);
                    for (const auto& p : callable->parameters.items) if (p.type) self(self, *p.type, false, false);
                }
                else if (const auto* callable = std::get_if<ClosureType>(&syntax)) {
                    for (auto capture : callable->captures) self(self, capture, false, false);
                    self(self, callable->result, false, false);
                    for (const auto& p : callable->parameters.items) if (p.type) self(self, *p.type, false, false);
                }
            };
            walk(walk, target, true, false);
            if (parameters.items.empty()) return false;
            if (!valid) return true;
            std::set<SourceRange> sites;
            for (const auto& parameter : parameters.items) if (parameter.name) sites.insert(parameter.name->at.source);
            for (const auto& use : names.at(file).uses) {
                if (use.range.begin < root.source.begin || use.range.end > root.source.end || !use.target.binding
                    || use.range == *use.target.binding || !sites.contains(*use.target.binding)) continue;
                fail(use.range, "type.trait-target-parameter", "A parameter declared in the implemented type cannot be reused in another position of that type.");
                valid = false;
            }
            if (!valid) return true;
            auto pattern = parameterPattern({file, ref.declaration.index}, parameters);
            if (!pattern) return true;
            pattern->signature = type(file, target);
            if (pattern->signature == deferred)
                fail(root.source, "type.trait-target", "Cannot resolve the implemented type pattern.");
            if (pattern->signature.index <= inferred.index || !deducibleImplementation(*pattern, root.source)) return true;
            NameIndex::TypeMembers members;
            NameIndex::addMembers(members, ast(file), std::get<TraitImplementationDecl>(syntaxOf(ref)).body.members);
            for (const auto& [name, member] : members.names) {
                if (member.kind != "method") continue;
                const auto method = *identityOf(member);
                constructedReceiverPatterns.emplace(Site{method.file, method.declaration.index}, pattern->signature);
            }
            for (auto op : members.operators)
                constructedReceiverPatterns.emplace(Site{op.file, op.declaration.index}, pattern->signature);
            auto& entries = constructedImplementations[result.table[pattern->signature].form];
            entries.push_back({ref, std::move(*pattern), std::move(parameters)});
            return true;
        }

        inline bool collectGenericImplementation(DeclarationRef ref, TypeID target) {
            const auto* referenced = identity(use(ref.file, target));
            if (!referenced) return false;
            auto declaration = *referenced;
            const auto* alias = std::get_if<AliasDecl>(&syntaxOf(declaration));
            if (alias && alias->trait) return false;
            if (alias && !alias->parameters) {
                const auto owner = declarationType(declaration);
                if (!genericDeclaration(owner)) return false;
                declaration = declarationOf(owner);
                alias = std::get_if<AliasDecl>(&syntaxOf(declaration));
            }
            const Site site{declaration.file, declaration.declaration.index};
            const auto pattern = typeParameters.find(site);
            if (pattern == typeParameters.end() && !alias) return false;
            const auto& syntax = ast(ref.file).types[target.index].syntax;
            const auto* named = std::get_if<NamedType>(&syntax);
            const auto* path = std::get_if<PathType>(&syntax);
            const auto* args = named && named->arguments ? &*named->arguments : path && path->segment.arguments ? &*path->segment.arguments : nullptr;
            if (!args || !std::ranges::all_of(args->items, [](const auto& arg) { return std::holds_alternative<ComptimeParameter>(arg); }))
                return false;
            const auto entireParameterList = [&](const GenericFunction& generic) {
                return std::ranges::equal(args->items, generic.parameters, [&](const auto& item, ID id) {
                    return std::get<ComptimeParameter>(item).pack == packParameters.contains(id);
                });
            };
            if (alias && alias->parameters) {
                auto& definition = typeAlias(declaration, *alias->parameters);
                if (!definition.parameters) return true;
                auto expanded = *definition.parameters;
                if (!entireParameterList(expanded)) return false;
                expanded.signature = aliasTarget(declaration, *alias, definition, expanded.parameters, args->at.source);
                if (expanded.signature.index <= inferred.index) return true;
                const auto& targetType = result.table[expanded.signature];
                if (targetType.form != TypeForm::Nominal || targetType.parts.empty() || !targetType.declaration) {
                    fail(args->at.source, "type.trait-target", "A generic implementation must target a parametric type.");
                    return true;
                }
                if (!deducibleImplementation(expanded, args->at.source)) return true;
                if (!bindImplementationParameters(ref, *args, expanded)) return true;
                aliasedImplementations[*targetType.declaration].emplace_back(ref, std::move(expanded), &*alias->parameters);
                implementationBodies[*targetType.declaration].push_back(std::get<TraitImplementationDecl>(syntaxOf(ref)).body.at.source);
                return true;
            }
            else {
                if (pattern == typeParameters.end() || !entireParameterList(pattern->second)) return false;
                if (!bindImplementationParameters(ref, *args, pattern->second)) return true;
                genericImplementations[site].push_back(ref);
            }
            implementationBodies[site].push_back(std::get<TraitImplementationDecl>(syntaxOf(ref)).body.at.source);
            return true;
        }

        inline bool implementationEnabled(DeclarationRef ref, ID owner, bool validate = false) {
            const auto& impl = std::get<TraitImplementationDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
            if (!impl.condition) return true;
            if (validate) {
                const auto cached = evaluatedConditions.find({ref.file, ref.declaration.index, result.table.valueType(owner), {}, {}});
                if (cached == evaluatedConditions.end()) return false;
                return cached->second.value.value_or(false);
            }
            const auto before = result.diagnostics.size();
            const auto evaluated = evaluateCondition(ref, impl.condition->expression, result.table.valueType(owner), {}, {});
            const auto answer = evaluated.value;
            if (!impl.forwarding) markBranch(impl.body.at.source, answer.value_or(false));
            if (evaluated.invalid) {
                if (impl.forwarding) {
                    // The two pointer forms can expose the same error in a
                    // single declaration condition.
                    const auto existing = result.diagnostics | std::views::take(before);
                    const auto duplicates = std::remove_if(result.diagnostics.begin() + before, result.diagnostics.end(), [&](const Diagnostic& issue) {
                        return std::ranges::any_of(existing, [&](const Diagnostic& earlier) {
                            return earlier.range == issue.range && earlier.code == issue.code && earlier.message == issue.message
                                && earlier.context == issue.context;
                        });
                    });
                    result.diagnostics.erase(duplicates, result.diagnostics.end());
                }
                return false;
            }
            if (!answer) {
                const auto at = impl.condition->at.source;
                if (conditionErrors.emplace(at.file, at.begin, at.file, at.begin).second)
                    fail(at, "type.declaration-condition", "A trait implementation condition must be known at compile time.",
                        evaluated.constantBranchFailure ? constantBranchHelp : "");
            }
            return answer.value_or(false);
        }

        inline bool containsTraitQuery(FileID file, SourceRange at) const {
            return std::ranges::any_of(ast(file).exprs, [&](const auto& node) {
                return at.begin <= node.source.begin && node.source.end <= at.end && std::holds_alternative<TraitQueryExpr>(node.syntax);
            });
        }

        inline bool checkImplementationCondition(DeclarationRef ref, std::optional<ID> owner = {}) {
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            if (!impl.condition) return true;
            const auto expression = impl.condition->expression;
            const auto at = ast(ref.file).exprs[expression.index].source;
            if (dependsOnParameter(at)) return true;
            // Concrete implementations still evaluate trait queries on demand.
            if (owner && containsTraitQuery(ref.file, at)) return true;
            if (!owner) {
                // A concrete lookup can already have evaluated this same independent condition.
                const auto cached = evaluatedConditions.lower_bound({ref.file, ref.declaration.index, {}, {}, {}});
                if (cached != evaluatedConditions.end()
                    && std::get<0>(cached->first) == ref.file && std::get<1>(cached->first) == ref.declaration.index)
                    return cached->second.value.value_or(false);
            }
            const auto before = result.diagnostics.size();
            const auto evaluated = evaluateCondition(ref, expression, owner, {}, {});
            const auto enabled = evaluated.value;
            if (!owner && !impl.forwarding) markBranch(impl.body.at.source, enabled.value_or(false));
            if (!enabled && !evaluated.invalid && result.diagnostics.size() == before)
                fail(at, "type.declaration-condition", "A trait implementation condition must be known at compile time.",
                    evaluated.constantBranchFailure ? constantBranchHelp : "");
            return enabled.value_or(false);
        }

        inline void collectTraits() {
            for (const auto& [file, input] : index.files) {
                for (std::size_t i = 0; i < input->ast.decls.size(); ++i) {
                    const auto& syntax = input->ast.decls[i].syntax;
                    const Site site{file, i};
                    if (const auto* trait = std::get_if<TraitDecl>(&syntax)) {
                        auto& members = traits[site];
                        members.enumeration = true; // Like an enum, a trait has public members by default.
                        members.typeBodies.push_back(trait->body.at.source);
                        NameIndex::addMembers(members, input->ast, trait->body.members);
                        checkMemberNames(members);
                        if (trait->parameters) collectParameters(site, *trait->parameters, traitParameters);
                    }
                    else if (const auto* impl = std::get_if<TraitImplementationDecl>(&syntax)) {
                        NameIndex::TypeMembers members;
                        NameIndex::addMembers(members, input->ast, impl->body.members);
                        checkMemberNames(members);
                        const auto check = [&](const auto& fn) {
                            if (fn.condition) fail(fn.condition->at.source, "type.trait-method-condition", "Write this condition on the trait or its implementation, not on the implementing function.");
                            const auto reject = [&](const auto& parameter) {
                                if (!parameter.defaults.empty())
                                    fail(parameter.at.source, "type.trait-default", "Declare parameter defaults on the trait, not on its implementation.");
                            };
                            if (fn.comptimeParameters) for (const auto& p : fn.comptimeParameters->items) reject(p);
                            for (const auto& p : fn.parameters.items) reject(p);
                        };
                        for (auto id : impl->body.members) {
                            if (const auto* wrapper = std::get_if<MemberDecl>(&input->ast.decls[id.index].syntax)) id = wrapper->declaration;
                            const auto& member = input->ast.decls[id.index].syntax;
                            if (const auto* fn = std::get_if<FunctionDecl>(&member)) check(*fn);
                            if (const auto* op = std::get_if<OperatorDecl>(&member)) check(*op);
                        }
                    }
                    else if (const auto* alias = std::get_if<AliasDecl>(&syntax); alias && alias->trait && alias->parameters)
                        collectParameters(site, *alias->parameters, traitParameters);
                }
            }
        }

        inline ID traitApplication(FileID file, DeclarationRef ref, const ComptimeArgumentList& args, bool path = false) {
            const Site site{ref.file, ref.declaration.index};
            const auto& node = syntaxOf(ref);
            const auto* trait = std::get_if<TraitDecl>(&node);
            const auto* alias = std::get_if<AliasDecl>(&node);
            const auto& params = trait ? trait->parameters : alias->parameters;
            if (!params) return fail(args.at.source, "type.argument-count", "This trait has no compile-time parameters.");
            collectParameters(site, *params, traitParameters);
            const auto pattern = traitParameters.find(site);
            if (pattern == traitParameters.end()) return invalidParameters(params) ? error : deferred;
            std::vector<ID> values(params->items.size(), deferred);
            std::vector<bool> supplied(values.size());
            ComptimeDefaultSites defaults;
            if (auto issue = checker().explicitArguments(file, args, *params, pattern->second, values, supplied, defaults, {}, {}, nullptr, nullptr, {}, nullptr, !path)) return *issue;
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (values[i] == deferred && (params->items[i].pack || !params->items[i].defaults.empty())) values[i] = defaultArgument(*params, pattern->second, values, i);
                if (values[i] == deferred) return path ? missingPathTraitArguments(args.at.source)
                    : fail(args.at.source, "type.deduction-missing", "A trait argument is missing.");
            }
            const auto id = trait && trait->name ?
                result.table.intern({TypeForm::Trait, std::string(interner.text(trait->name->symbol)), values, {}, site})
                : deferred;
            if (collectingImplementations) pendingRequirements.push_back({&*params, values, args.at.source, id});
            else if (!requirements(*params, values, args.at.source)) return error;
            recordComptimeDefaults(defaults, values);
            if (alias) {
                if (std::ranges::any_of(params->items, &ComptimeParameter::pack)) {
                    auto& definition = typeAlias(ref, *params);
                    return traitAlias(aliasTarget(ref, *alias, definition, values, args.at.source));
                }
                if (!activeTraitAliases.insert(site).second)
                    return fail(args.at.source, "type.declaration-cycle", "This trait alias depends on itself.");
                const auto target = type(ref.file, alias->target);
                activeTraitAliases.erase(site);
                return traitAlias(substitute(pattern->second, target, values));
            }
            return id == deferred ? error : id;
        }

        inline ID traitOperand(FileID file, TypeOrExpr operand) {
            if (const auto* value = std::get_if<ExprID>(&operand)) {
                const auto& syntax = ast(file).exprs[value->index].syntax;
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) return traitOperand(file, group->expression);
                if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                    const auto op = interner.text(binary->operation);
                    if (op == "|" || op == "&")
                        return combination(op, traitOperand(file, binary->left), traitOperand(file, binary->right));
                }
            }
            return typeArgument(file, operand);
        }

        inline std::optional<bool> satisfies(ID owner, ID constraint, SourceRange at) {
            owner = result.table.valueType(owner);
            constraint = result.table.valueType(constraint);
            const auto& shape = result.table[constraint];
            if (shape.form == TypeForm::TraitCombination) {
                const bool intersection = shape.name == "&";
                for (auto part : shape.parts) {
                    const auto meets = satisfies(owner, part, at);
                    if (!meets || *meets != intersection) return meets;
                }
                return intersection;
            }
            if (shape.form == TypeForm::Function) {
                const auto& actual = result.table[owner];
                return (actual.form == TypeForm::Closure || actual.form == TypeForm::Function)
                    && actual.parts == shape.parts
                    && actual.transfers == shape.transfers;
            }
            if (shape.form != TypeForm::Trait) return constraint == owner;
            if (result.table[owner].form == TypeForm::TraitSelf) return result.table[owner].parts.front() == constraint;
            const auto found = implementation(owner, constraint, at);
            if (found.failed) return {};
            return found.value != nullptr;
        }

        inline bool requirements(
            const ComptimeParameterList& params,
            const std::vector<ID>& args,
            SourceRange at,
            std::optional<ID> owner = {},
            std::optional<ID> enclosingTrait = {},
            ArgumentFailure* pending = nullptr
        ) {
            if (params.items.size() > args.size()) return true;
            const auto offset = args.size() - params.items.size();
            for (std::size_t i = 0; i < params.items.size(); ++i) {
                const auto argument = runtimeType(args[offset + i]);
                const auto& group = result.table[argument];
                const auto elements = group.form == TypeForm::Pack ? group.parts : std::vector<ID>{argument};
                for (std::size_t element = 0; element < elements.size(); ++element) {
                    const auto arg = elements[element];
                    ID wanted = deferred;
                    const auto& param = params.items[i];
                    // Only the implementation can answer constraints about self.
                    // Member lookup inside the body still sees the declaring trait.
                    if (!concreteType(arg) || result.table[arg].form == TypeForm::TraitSelf || !param.name) continue;
                    const auto kind = result.table[arg].form;
                    const bool trait = kind == TypeForm::Trait || kind == TypeForm::TraitCombination;
                    if (param.category) {
                        const auto name = interner.text(*param.category);
                        const auto* members = membersOf(result.table.valueType(arg));
                        if ((name == "trait") == trait && (name != "enum" || (members && members->enumeration))) continue;
                    }
                    else if (param.constraint) {
                        auto constraint = type(param.at.source.file, *param.constraint);
                        if (kind == TypeForm::ValueArgument) continue;
                        GenericFunction pattern;
                        std::vector<ID> values;
                        for (std::size_t j = 0; j < i; ++j) {
                            if (!params.items[j].name) continue;
                            const auto source = params.items[j].name->at.source;
                            if (auto binding = global.bindings.find({source.file, source.begin}); binding != global.bindings.end()) {
                                pattern.parameters.push_back(binding->second);
                                values.push_back(args[offset + j]);
                            }
                        }
                        constraint = runtimeType(specializeMember(substitute(pattern, constraint, values), owner, enclosingTrait));
                        if (!concreteType(constraint)) continue;
                        wanted = constraint;
                        const auto meets = satisfies(arg, constraint, at);
                        if (!meets) return false;
                        if (*meets) continue;
                        if (hasCompoundHole(arg)) { explainFailure(); return false; }
                    }
                    else continue;
                    argumentFailure(at, {&param, arg, wanted, element}, pending);
                    return false;
                }
            }
            return true;
        }

        struct QueryRequirement {
            ID type = deferred;
            std::optional<DeclarationRef> open;
            char operation = '\0';
            std::vector<QueryRequirement> parts;
        };

        inline QueryRequirement queryType(ID type) {
            type = result.table.valueType(type);
            const auto& shape = result.table[type];
            QueryRequirement requirement{.type = type};
            if (shape.form == TypeForm::TraitCombination) {
                if (shape.name.empty()) return queryType(shape.parts.front());
                requirement.operation = shape.name.front();
                for (auto part : shape.parts) requirement.parts.push_back(queryType(part));
            }
            return requirement;
        }

        inline QueryRequirement queryRequirement(FileID file, TypeOrExpr operand) {
            const auto combine = [&](Symbol op, TypeOrExpr left, TypeOrExpr right) {
                return QueryRequirement{.operation = interner.text(op).front(),
                    .parts = {queryRequirement(file, left), queryRequirement(file, right)}};
            };
            if (const auto* expr = std::get_if<ExprID>(&operand)) {
                const auto& syntax = ast(file).exprs[expr->index].syntax;
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) return queryRequirement(file, group->expression);
                if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) return queryRequirement(file, wrapped->type);
                if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                    const auto op = interner.text(binary->operation);
                    if (op == "|" || op == "&") return combine(binary->operation, binary->left, binary->right);
                }
                if (const auto* postfix = std::get_if<PostfixExpr>(&syntax); postfix && interner.text(postfix->operation) == "!") {
                    if (openTypeDeclaration(file, postfix->operand)) return queryRequirement(file, postfix->operand);
                }
            }
            else {
                const auto& syntax = ast(file).types[std::get<TypeID>(operand).index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) return queryRequirement(file, group->type);
                if (const auto* combined = std::get_if<TraitCombinationType>(&syntax)) return combine(combined->operation, combined->left, combined->right);
                if (const auto* qualified = std::get_if<QualifierType>(&syntax); qualified && interner.text(qualified->qualifier) == "!") {
                    if (openTypeDeclaration(file, qualified->type)) return queryRequirement(file, qualified->type);
                }
            }
            if (auto open = openTypeDeclaration(file, operand)) {
                if (const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*open))) {
                    const auto at = operandRange(file, operand);
                    const auto pattern = openAliasPattern(*open, *alias, at);
                    if (pattern.signature == error) return {.type = error};
                    const bool combined = result.table[pattern.signature].form == TypeForm::TraitCombination;
                    if (combined || !deduciblePattern(pattern)) {
                        const auto before = result.diagnostics.size();
                        const auto issue = fail(at, "type.deduction-missing", combined
                            ? "A query must supply the arguments of a parametric alias for a union or intersection."
                            : "The query cannot deduce each compile-time parameter from the original type of this alias.");
                        markDefinitionOperation(before, at);
                        return {.type = issue};
                    }
                    return {.type = pattern.signature, .open = *open};
                }
                return {.open = *open};
            }
            return queryType(traitOperand(file, operand));
        }

        inline bool openRequirementMatches(const QueryRequirement& requirement, ID actual, SourceRange at) {
            const auto ref = *requirement.open;
            const auto* alias = std::get_if<AliasDecl>(&syntaxOf(ref));
            if (!alias) return result.table[actual].declaration == Site{ref.file, ref.declaration.index};
            const auto pattern = openAliasPattern(ref, *alias, at);
            std::vector<ID> values(pattern.parameters.size(), deferred);
            const std::vector<bool> fixed(values.size());
            if (pattern.match(result.table, pattern.signature, actual, values, fixed) != GenericFunction::Match::Success
                || std::ranges::any_of(values, [&](ID value) { return !concreteType(value); })
                || result.table.valueType(substitute(pattern, pattern.signature, values)) != actual) return false;
            ArgumentFailure ignored;
            return requirements(*alias->parameters, values, at, {}, {}, &ignored);
        }

        inline std::optional<bool> queryLeaf(const QueryRequirement& requirement, ID subject, SourceRange at) {
            subject = runtimeType(subject);
            const auto type = runtimeType(requirement.type);
            if (result.table[subject].form == TypeForm::Trait)
                return requirement.open ? openRequirementMatches(requirement, subject, at) : type == subject;
            if (!requirement.open) return satisfies(subject, type, at);
            const auto& syntax = syntaxOf(*requirement.open);
            const auto* alias = std::get_if<AliasDecl>(&syntax);
            const bool trait = std::holds_alternative<TraitDecl>(syntax)
                || (alias && (result.table[requirement.type].form == TypeForm::Trait || traitKindParameters.contains(requirement.type)));
            if (!trait) return openRequirementMatches(requirement, subject, at);
            if (result.table[subject].form == TypeForm::TraitSelf)
                return openRequirementMatches(requirement, result.table[subject].parts.front(), at);
            std::vector<ID> identities;
            if (const auto* entries = implementationsFor(subject)) {
                for (const auto& entry : *entries) identities.push_back(entry.identity);
            }
            std::ranges::sort(identities);
            identities.erase(std::ranges::unique(identities).begin(), identities.end());
            bool found = false;
            for (auto identity : identities) {
                if (!openRequirementMatches(requirement, identity, at)) continue;
                const auto match = implementation(subject, identity, at);
                if (match.failed) return {};
                found |= match.value != nullptr;
            }
            return found;
        }

        // Keep one clause at a time while distributing. The two universal
        // operators (& on the left and | on the right) split the clauses.
        struct QueryClauses {
            std::vector<const QueryRequirement*> pending;
            std::vector<const QueryRequirement*> leaves;
            char split;

            std::optional<bool> all(const auto& test) {
                if (pending.empty()) return test(leaves);
                const auto& next = *pending.back();
                pending.pop_back();
                std::optional<bool> answer = true;
                if (next.operation == split) {
                    for (const auto& part : next.parts) {
                        pending.push_back(&part);
                        answer = all(test);
                        pending.pop_back();
                        if (!answer.value_or(false)) break;
                    }
                }
                else if (next.operation) {
                    for (const auto& part : next.parts | std::views::reverse) pending.push_back(&part);
                    answer = all(test);
                    pending.resize(pending.size() - next.parts.size());
                }
                else {
                    leaves.push_back(&next);
                    answer = all(test);
                    leaves.pop_back();
                }
                pending.push_back(&next);
                return answer;
            }
        };

        inline std::optional<bool> queryMatches(const QueryRequirement& requirement, const QueryRequirement& subject, SourceRange at) {
            if (!requirement.operation && !subject.operation) return queryLeaf(requirement, subject.type, at);
            QueryClauses left{{&requirement}, {}, '&'};
            return left.all([&](const auto& requirements) {
                QueryClauses right{{&subject}, {}, '|'};
                return right.all([&](const auto& subjects) -> std::optional<bool> {
                    for (const auto* x : requirements) for (const auto* y : subjects) {
                        const auto answer = queryLeaf(*x, y->type, at);
                        if (!answer || *answer) return answer;
                    }
                    return false;
                });
            });
        }

        inline bool cursorHasConstraint(ID subject, ID constraint) {
            const auto implies = [&](this const auto& implies, ID written) -> bool {
                if (written == constraint) return true;
                const auto& type = result.table[written];
                if (type.form != TypeForm::TraitCombination || type.parts.empty()) return false;
                const auto matches = [&](ID part) { return implies(part); };
                return type.name == "|" ? std::ranges::all_of(type.parts, matches) : std::ranges::any_of(type.parts, matches);
            };
            const auto site = result.table[subject].declaration;
            if (site && result.table[subject].form == TypeForm::Parameter) {
                const auto& syntax = ast(site->first).decls[site->second].syntax;
                const auto* params = std::visit([](const auto& decl) -> const std::optional<ComptimeParameterList>* {
                    if constexpr (requires { decl.comptimeParameters; }) return &decl.comptimeParameters;
                    else if constexpr (requires { decl.parameters; }) {
                        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(decl.parameters)>, std::optional<ComptimeParameterList>>)
                            return &decl.parameters;
                    }
                    return nullptr;
                }, syntax);
                if (params && *params) for (const auto& param : (**params).items) {
                    if (!param.name || !param.constraint) continue;
                    const auto binding = global.bindings.find({site->first, param.name->at.source.begin});
                    if (binding != global.bindings.end() && binding->second == subject && implies(type(site->first, *param.constraint)))
                        return true;
                }
            }
            return cursorBranchProves([&](FileID file, const ExprSyntax& syntax) {
                const auto* query = std::get_if<TraitQueryExpr>(&syntax);
                return query && typeArgument(file, query->subject) == subject && implies(traitOperand(file, query->trait));
            });
        }

        inline bool cursorBranchProves(llvm::function_ref<bool(FileID, const ExprSyntax&)> predicate) {
            if (!cursorBody || !cursorBody->placeholder) return false;
            const auto file = cursorBody->placeholder->file, offset = cursorBody->placeholder->begin;
            const auto& tree = ast(file);
            const auto condition = [&](this const auto& condition, ExprID expression) -> bool {
                const auto& syntax = tree.exprs[expression.index].syntax;
                if (const auto* group = std::get_if<GroupExpr>(&syntax)) return condition(group->expression);
                if (const auto* binary = std::get_if<BinaryExpr>(&syntax); binary && interner.text(binary->operation) == "&&")
                    return condition(binary->left) || condition(binary->right);
                return predicate(file, syntax);
            };
            const auto inside = [&](const auto& at) { return at.begin <= offset && offset < at.end; };
            for (const auto& node : tree.stmts)
                if (const auto* branch = std::get_if<IfStmt>(&node.syntax); branch
                    && inside(tree.stmts[branch->thenBranch.index].source) && condition(branch->head.condition)) return true;
            for (const auto& node : tree.exprs)
                if (const auto* branch = std::get_if<IfExpr>(&node.syntax); branch) {
                    const auto range = std::visit([&](const auto& id) {
                        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(id)>, StmtID>) return tree.stmts[id.index].source;
                        else return tree.exprs[id.index].source;
                    }, branch->thenBranch);
                    if (inside(range) && condition(branch->head.condition)) return true;
                }
            return false;
        }

        inline ID traitQuery(FileID file, ExprID id, const TraitQueryExpr& query, ExpressionUse context) {
            const auto constraint = queryRequirement(file, query.trait);
            auto& info = record(file, id);
            ID owner = deferred;
            if (const auto* expr = std::get_if<ExprID>(&query.subject); expr && !checker().namesType(file, *expr)
                && !checker().writtenTraitCombination(file, query.subject)) {
                owner = checker().expression(file, *expr, fixedType(deferred), false, context == ExpressionUse::Projection ? context : ExpressionUse::Value);
                info.traitReceiver = *expr;
            }
            else owner = typeArgument(file, query.subject);
            const auto everyLeaf = [&](this const auto& self, const QueryRequirement& requirement, const auto& test) -> bool {
                if (!requirement.operation) return test(requirement);
                return std::ranges::all_of(requirement.parts, [&](const auto& part) { return self(part, test); });
            };
            if (owner == error || !everyLeaf(constraint, [](const auto& leaf) { return leaf.type != error; })) return error;
            owner = result.table.valueType(owner);
            const auto subject = queryType(owner);
            const auto form = result.table[subject.type].form;
            const bool hasMembers = !constraint.operation && !constraint.open && result.table[constraint.type].form == TypeForm::Trait
                && form != TypeForm::Trait && form != TypeForm::TraitCombination && !traitKindParameters.contains(owner);
            const auto queryTypeID = [&] {
                if (hasMembers) return result.table.intern({TypeForm::TraitImplementation, "trait implementation", {owner, constraint.type}, {}, result.table[constraint.type].declaration});
                return result.table.intern({TypeForm::TraitImplementation, "trait query"});
            };
            if (!concreteType(owner) || !everyLeaf(constraint, [&](const auto& leaf) { return leaf.open || concreteType(leaf.type); })) {
                if (checkingCursorMethodCondition && !constraint.operation && !constraint.open
                    && result.table[constraint.type].form == TypeForm::Trait && cursorHasConstraint(owner, constraint.type)) {
                    info.constantBits = true;
                    return queryTypeID();
                }
                if (checkingDefinitions && ((hasMembers && owner.index > inferred.index)
                    || constraint.operation || constraint.open || form == TypeForm::Trait || form == TypeForm::TraitCombination
                    || traitKindParameters.contains(owner))) return queryTypeID();
                return deferred;
            }
            // Queries inspect the implementing type, but the receiver and the
            // method signature keep the abstract self type of the default body.
            if (shortCircuited) info.constantBits = false;
            else if (!validatingDefault() || result.table[owner].form != TypeForm::TraitSelf) {
                const auto answer = queryMatches(constraint, subject, ast(file).exprs[id.index].source);
                if (!answer) return error;
                info.constantBits = *answer;
            }
            return queryTypeID();
        }

        inline void indexOutOfLineImplementation(DeclarationRef ref, TypeID target) {
            const auto& nodes = ast(ref.file).types;
            const auto* syntax = &nodes[target.index].syntax;
            while (const auto* group = std::get_if<GroupType>(syntax)) syntax = &nodes[group->type.index].syntax;
            const auto* qualifier = std::get_if<QualifierType>(syntax);
            const auto writtenMutable = qualifier && interner.text(qualifier->qualifier) == "!";
            if (!writtenMutable && collectGenericImplementation(ref, target)) return;
            if (!writtenMutable && collectConstructedImplementation(ref, target)) return;
            const auto owner = writtenMutable ? deferred : type(ref.file, target);
            if (writtenMutable || owner != result.table.valueType(owner)) {
                fail(
                    nodes[target.index].source,
                    "type.trait-mutable-target",
                    "A trait implementation target must be written without an outermost `!`.",
                    "Use the type without the outermost `!`."
                );
                return;
            }
            if (owner == deferred)
                fail(nodes[target.index].source, "type.trait-target", "Cannot resolve the implemented type.");
            if (owner.index <= inferred.index) return;
            indexImplementation(ref, owner);
            if (result.table[owner].form == TypeForm::Function && implementationOwners.contains({ref.file, ref.declaration.index}))
                functionImplementations[owner].push_back(ref);
        }

        inline void checkFunctionClosureOverlaps() {
            if (functionImplementations.empty()) return;
            for (auto& [type, entries] : implementations) {
                const auto function = closureFunction(type);
                if (!function) continue;
                const auto found = implementations.find(*function);
                if (found == implementations.end()) continue;
                std::erase_if(entries, [&](const ImplementedTrait& closure) {
                    const auto& declaration = std::get<TraitImplementationDecl>(syntaxOf(closure.implementation));
                    if (declaration.condition) return false;
                    const auto previous = std::ranges::min_element(found->second, {}, [&](const ImplementedTrait& entry) {
                        const auto& other = std::get<TraitImplementationDecl>(syntaxOf(entry.implementation));
                        return std::tuple{other.condition.has_value() || entry.identity != closure.identity,
                            index.files.at(entry.at.file)->path, entry.at.begin};
                    });
                    if (previous == found->second.end() || previous->identity != closure.identity
                        || std::get<TraitImplementationDecl>(syntaxOf(previous->implementation)).condition) return false;
                    rejectedImplementationDefinitions.emplace(closure.implementation.file, closure.implementation.declaration.index);
                    fail(closure.at, "type.duplicate-implementation", "The function type's implementation also covers this closure type.", {},
                        {{previous->at, "Implementation for the function type"}});
                    return true;
                });
            }
        }

        inline ID implementationTrait(DeclarationRef ref) {
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            if (impl.trait.empty() || !impl.trait.back().name) return error;
            const auto& segment = impl.trait.back();
            const auto at = segment.name->at.source;
            const auto& uses = names.at(ref.file).uses;
            const auto name = std::ranges::find_if(uses, [&](const NameUse& u) { return u.range.begin == at.begin && identityOf(u.target); });
            if (name == uses.end()) return error;
            const auto target = *identityOf(name->target);
            const auto& node = syntaxOf(target);
            if (!std::holds_alternative<TraitDecl>(node) && !std::holds_alternative<AliasDecl>(node))
                return fail(at, "type.trait", "An implementation must name a trait.");
            return segment.arguments ? traitApplication(ref.file, target, *segment.arguments) : declarationType(target);
        }

        inline ImplementedTrait describeImplementation(DeclarationRef ref, ID trait) {
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            ImplementedTrait entry{declarationOf(trait), trait, ref, impl.trait.back().name->at.source};
            const auto& members = traits.at(*result.table[trait].declaration);
            for (auto op : members.operators)
                if (operatorDecl(op).body) entry.defaults.push_back(op);
            NameIndex::TypeMembers definitions;
            NameIndex::addMembers(definitions, ast(ref.file), impl.body.members);
            entry.operators = std::move(definitions.operators);
            for (const auto& [symbol, member] : definitions.names)
                if (member.kind == "method") entry.methods.emplace(symbol, *identityOf(member));
            return entry;
        }

        struct GenericImplementation {
            DeclarationRef declaration;
            GenericFunction target;
            ID trait = deferred;
            const ComptimeParameterList* parameters = nullptr;
        };

        inline bool validImplementationModule(DeclarationRef ref, ID owner, ID trait) {
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            const auto module = index.graph.files.at(ref.file).module;
            const auto& type = result.table[owner];
            if (impl.inlineImplementation || module == index.graph.files.at(declarationOf(trait).file).module
                || (type.form == TypeForm::Nominal && type.declaration && module == index.graph.files.at(type.declaration->first).module)) return true;
            fail(impl.trait.back().name->at.source, "type.trait-module", "An implementation belongs in the module of the trait or of the type.");
            rejectedImplementationDefinitions.emplace(ref.file, ref.declaration.index);
            return false;
        }

        inline std::vector<GenericImplementation> genericImplementationPatterns() {
            std::vector<GenericImplementation> patterns;
            for (const auto& [site, pattern] : typeParameters) {
                const auto& members = index.members.at(site);
                const auto external = genericImplementations.find(site);
                if (members.implementations.empty() && external == genericImplementations.end()) continue;
                const DeclarationRef ref{site.first, DeclID{site.second}};
                const auto& syntax = syntaxOf(ref);
                const auto* record = std::get_if<TypeDecl>(&syntax);
                const auto& name = record ? record->name : std::get<EnumDecl>(syntax).name;
                if (!name) continue;
                auto shape = result.table[nominal(ref, *name)];
                shape.parts = pattern.parameters;
                auto target = pattern;
                target.signature = result.table.intern(std::move(shape));
                for (auto ref : members.implementations) patterns.push_back({ref, target});
                if (external != genericImplementations.end())
                    for (auto ref : external->second) patterns.push_back({ref, target});
            }
            for (const auto& [form, entries] : constructedImplementations)
                for (const auto& entry : entries) patterns.push_back({entry.implementation, entry.pattern, deferred, &entry.parameters});
            for (const auto& [site, entries] : aliasedImplementations)
                for (const auto& entry : entries) patterns.push_back({entry.implementation, entry.pattern, deferred, entry.parameters});
            std::ranges::sort(patterns, {}, [&](const GenericImplementation& entry) {
                const auto ref = entry.declaration;
                return std::tuple{index.files.at(ref.file)->path, ast(ref.file).decls[ref.declaration.index].source.begin, ref.file};
            });
            for (auto& entry : patterns) {
                entry.trait = implementationTrait(entry.declaration);
                if (result.table[entry.trait].form == TypeForm::Trait
                    && !validImplementationModule(entry.declaration, entry.target.signature, entry.trait)) entry.trait = error;
            }
            return patterns;
        }

        inline bool equivalentImplementations(const GenericImplementation& first, const GenericImplementation& second) {
            const auto& from = first.target;
            const auto& to = second.target;
            if (from.parameters.size() != to.parameters.size()) return false;
            std::vector<ID> renamed(from.parameters.size(), deferred);
            const auto map = [&](this const auto& self, ID a, ID b) -> bool {
                const auto parameter = std::ranges::find(from.parameters, a);
                if (parameter != from.parameters.end()) {
                    if (std::ranges::find(to.parameters, b) == to.parameters.end()) return false;
                    auto& bound = renamed[parameter - from.parameters.begin()];
                    if (bound != deferred) return bound == b;
                    if (std::ranges::find(renamed, b) != renamed.end()) return false;
                    bound = b;
                    return true;
                }
                const auto& x = result.table[a];
                const auto& y = result.table[b];
                if (x.form != y.form || x.declaration != y.declaration || x.lengthParameter.has_value() != y.lengthParameter.has_value()) return false;
                if (x.lengthParameter && !self(*x.lengthParameter, *y.lengthParameter)) return false;
                return std::ranges::equal(x.parts, y.parts, [&](ID l, ID r) { return self(l, r); })
                    && std::ranges::equal(x.captures, y.captures, [&](ID l, ID r) { return self(l, r); });
            };
            if (!map(from.signature, to.signature) || std::ranges::find(renamed, deferred) != renamed.end()) return false;
            for (std::size_t i = 0; i < renamed.size(); ++i) {
                const auto a = from.parameters[i];
                const auto b = renamed[i];
                const auto& x = result.table[a];
                const auto& y = result.table[b];
                if (x.form != y.form || packParameters.contains(a) != packParameters.contains(b)
                    || traitKindParameters.contains(a) != traitKindParameters.contains(b)
                    || !std::ranges::equal(x.parts, y.parts, [&](ID l, ID r) { return substitute(from, l, renamed) == r; })) return false;
            }
            return substitute(from, from.signature, renamed) == to.signature && substitute(from, first.trait, renamed) == second.trait;
        }

        inline void checkDuplicateImplementations(const std::vector<GenericImplementation>& patterns) {
            std::map<std::pair<Site, TypeForm>, std::vector<const GenericImplementation*>> prior;
            for (const auto& entry : patterns) {
                const auto ref = entry.declaration;
                const auto& trait = result.table[entry.trait];
                const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
                if (trait.form != TypeForm::Trait || impl.condition) continue;
                auto& candidates = prior[{*trait.declaration, result.table[entry.target.signature].form}];
                const auto previous = std::ranges::find_if(candidates, [&](const auto* other) { return equivalentImplementations(*other, entry); });
                if (previous == candidates.end()) {
                    candidates.push_back(&entry);
                    continue;
                }
                const auto first = (*previous)->declaration;
                rejectedImplementationDefinitions.emplace(ref.file, ref.declaration.index);
                fail(impl.trait.back().name->at.source, "type.duplicate-implementation", "The trait is already implemented for the same type pattern.", {},
                    {{ast(first.file).decls[first.declaration.index].source, "Previous implementation"}});
            }
        }

        inline ID forwardingPointee(ID owner) const {
            return result.table[owner].form == TypeForm::Pointer ? result.table.pointedTrait(owner) : deferred;
        }

        inline void rejectForwardingForm(DeclarationRef ref, bool forwarding) {
            const auto at = ast(ref.file).decls[ref.declaration.index].source;
            if (!invalidForwardingForms.insert(at).second) return;
            fail(at, "type.trait-pointer-forwarding",
                forwarding ? "A forwarding implementation requires a pointer to the same trait."
                    : "An implementation for a pointer to its own trait uses `;` as its body.");
        }

        inline void indexImplementation(DeclarationRef ref, ID owner, bool specialized = false, const GenericFunction* pattern = nullptr, const std::vector<ID>& arguments = {}, std::optional<ID> matchedTarget = {}) {
            if (!concreteType(owner) || rejectedImplementationDefinitions.contains({ref.file, ref.declaration.index})) return;
            auto identity = implementationTrait(ref);
            if (identity == error) return;
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            const auto& segment = impl.trait.back();
            const auto at = segment.name->at.source;
            if (pattern) identity = substitute(*pattern, identity, arguments);
            const auto written = identity;
            if (specialized) identity = specializeType(owner, identity);
            if (result.table[identity].form != TypeForm::Trait) {
                if (identity != error) fail(at, "type.trait", "An implementation needs one concrete trait.");
                return;
            }
            const auto& type = result.table[owner];
            if (!specialized && !validImplementationModule(ref, owner, identity)) return;
            if (!specialized) checker().checkImplementationInterface(segment, owner, identity);
            const bool sameTraitPointer = forwardingPointee(owner) == identity;
            if (impl.forwarding != sameTraitPointer) {
                if (specialized) implementations[owner].emplace_back(describeImplementation(ref, identity)).invalidForwardingForm = true;
                else if (implementationEnabled(ref, owner)) rejectForwardingForm(ref, impl.forwarding);
                return;
            }
            auto& entry = implementations[owner].emplace_back(describeImplementation(ref, identity));
            if (written != identity) entry.writtenTrait = written;
            if (impl.forwarding) {
                entry.pointerForwarded = true;
                entry.forwardsReadOnlyPointer = result.table[matchedTarget.value_or(owner)].parts.front() == identity;
                forwardingTraitDeclarations.insert(*result.table[identity].declaration);
                if (!specialized) pointerForwarding[identity].emplace_back(owner, ref);
                if (!specialized && entry.forwardsReadOnlyPointer) {
                    const auto writable = result.table.wrap(TypeForm::Pointer, bindingType(identity, true));
                    implementations[writable].push_back(entry);
                    pointerForwarding[identity].emplace_back(writable, ref);
                }
            }
            if (!specialized) {
                if (!impl.inlineImplementation && type.form == TypeForm::Nominal && type.declaration)
                    implementationBodies[*type.declaration].push_back(impl.body.at.source);
                implementationOwners.emplace(Site{ref.file, ref.declaration.index}, owner);
                for (auto op : entry.operators) implementationOwners.emplace(Site{op.file, op.declaration.index}, owner);
            }
        }

        inline const std::vector<ImplementedTrait>* implementationsFor(ID owner) {
            owner = result.table.valueType(owner);
            const auto* members = membersOf(owner);
            if (concreteType(owner) && indexedSpecializations.insert(owner).second) {
                if (const auto function = closureFunction(owner)) {
                    if (const auto found = functionImplementations.find(*function); found != functionImplementations.end())
                        for (auto ref : found->second) indexImplementation(ref, owner, true);
                }
                if (auto found = constructedImplementations.find(result.table[owner].form); found != constructedImplementations.end()) {
                    for (const auto& impl : found->second) {
                        const auto& pattern = impl.pattern;
                        if (result.table.pointedTrait(owner) != deferred && result.table.pointedTrait(pattern.signature) == deferred) continue;
                        const auto& declaration = std::get<TraitImplementationDecl>(syntaxOf(impl.implementation));
                        auto matchedOwner = owner;
                        const auto pointee = forwardingPointee(owner);
                        if (declaration.forwarding && pointee != deferred && result.table[pattern.signature].parts.front() == forwardingPointee(pattern.signature))
                            matchedOwner = result.table.wrap(TypeForm::Pointer, pointee);
                        std::vector<ID> arguments(pattern.parameters.size(), deferred);
                        const std::vector<bool> fixed(arguments.size());
                        if (pattern.match(result.table, pattern.signature, matchedOwner, arguments, fixed) != GenericFunction::Match::Success
                            || std::ranges::any_of(arguments, [&](ID value) { return !concreteType(value); })
                            || substitute(pattern, pattern.signature, arguments) != matchedOwner) continue;
                        ArgumentFailure ignored;
                        if (!requirements(impl.parameters, arguments, impl.parameters.at.source, {}, {}, &ignored)) continue;
                        for (std::size_t i = 0; i < arguments.size(); ++i) implementationArguments[owner].emplace(pattern.parameters[i], arguments[i]);
                        indexImplementation(impl.implementation, owner, true, &pattern, arguments, matchedOwner);
                    }
                }
                if (members && !result.table[owner].parts.empty()) {
                    for (auto impl : members->implementations) indexImplementation(impl, owner, true);
                    const auto site = *result.table[owner].declaration;
                    if (auto found = genericImplementations.find(site); found != genericImplementations.end())
                        for (auto impl : found->second) indexImplementation(impl, owner, true);
                    if (auto found = aliasedImplementations.find(site); found != aliasedImplementations.end())
                        for (const auto& impl : found->second) {
                            const auto& pattern = impl.pattern;
                            std::vector<ID> arguments(pattern.parameters.size(), deferred);
                            const std::vector<bool> fixed(arguments.size());
                            if (pattern.match(result.table, pattern.signature, owner, arguments, fixed) != GenericFunction::Match::Success
                                || std::ranges::any_of(arguments, [&](ID value) { return !concreteType(value); })
                                || runtimeType(substitute(pattern, pattern.signature, arguments)) != owner) continue;
                            ArgumentFailure ignored;
                            const auto at = ast(impl.implementation.file).decls[impl.implementation.declaration.index].source;
                            if (!requirements(*impl.parameters, arguments, at, {}, {}, &ignored)) continue;
                            for (std::size_t i = 0; i < arguments.size(); ++i)
                                implementationArguments[owner].emplace(pattern.parameters[i], arguments[i]);
                            indexImplementation(impl.implementation, owner, true, &pattern, arguments);
                        }
                }
                if (members && members->enumeration && !members->blocks.empty()) {
                    const auto ref = members->blocks.front();
                    const auto& en = std::get<EnumDecl>(syntaxOf(ref));
                    if (en.trait) addForwarding(owner, ref.file, *en.trait, specializeType(owner, type(ref.file, *en.trait)));
                }
            }
            const auto it = implementations.find(owner);
            return it == implementations.end() ? nullptr : &it->second;
        }

        inline bool firstPointerForwardingOverlap(ID owner, const ImplementedTrait& first, const ImplementedTrait& second) {
            if (!first.pointerForwarded || !second.pointerForwarded) return true;
            if (first.forwardsReadOnlyPointer && second.forwardsReadOnlyPointer)
                owner = result.table.wrap(TypeForm::Pointer, first.identity);
            const auto [left, right] = std::minmax(first.at, second.at);
            return pointerForwardingOverlaps.emplace(owner, first.identity, left, right).second;
        }

        struct ImplementationQuery {
            const ImplementedTrait* value = nullptr;
            bool failed = false;
        };

        struct PendingPointerDefault {
            ID owner;
            ImplementedTrait implementation;
            SourceRange use;
        };
        std::vector<PendingPointerDefault> pendingPointerDefaults;
        bool checkingPointerDefaults = false;

        inline void finishPointerDefaults() {
            if (checkingPointerDefaults) return;
            checkingPointerDefaults = true;
            while (!pendingPointerDefaults.empty()) {
                const auto pending = std::exchange(pendingPointerDefaults, {});
                for (const auto& [owner, implementation, at] : pending) checker().validatePointerDefaults(owner, implementation, at);
            }
            checkingPointerDefaults = false;
        }

        inline ImplementationQuery implementation(ID owner, ID trait, SourceRange at) {
            owner = result.table.valueType(owner);
            const auto key = std::pair{owner, trait};
            const bool outermost = activeTraitQueries.empty();
            const auto cycle = [&] {
                ++traitCycleFailures;
                ++traitQueryFailures;
                cyclicTraitQueries.insert(key);
                if (outermost && traitQueryErrors.emplace(key, at).second && std::ranges::none_of(result.diagnostics, [&](const Diagnostic& issue) {
                    return issue.range == at && issue.code == "type.trait-condition-cycle";
                }))
                    fail(at, "type.trait-condition-cycle", "The trait implementation condition depends on the answer to this query.");
                explainFailure();
                return ImplementationQuery{nullptr, true};
            };
            if (const auto found = activeTraitQueries.find(key); found != activeTraitQueries.end()) {
                if (evaluatingDupCondition && found->second < evaluatingDupCondition->traitDepth) {
                    reportDupCycle();
                    return {nullptr, true};
                }
                return cycle();
            }
            if (cyclicTraitQueries.contains(key)) return cycle();
            activeTraitQueries.emplace(key, activeTraitQueries.size());
            struct QueryScope {
                TraitMatching& checker;
                std::pair<ID, ID> key;
                ~QueryScope() { checker.activeTraitQueries.erase(key); }
            } scope{*this, key};
            const auto query = [&]() -> ImplementationQuery {
                const auto before = traitCycleFailures;
                const auto beforeQueries = traitQueryFailures;
                const auto beforeDup = dupCycleFailures;
                const ImplementedTrait* selected = nullptr;
                if (const auto* entries = implementationsFor(owner)) for (const auto& item : *entries) {
                    if (item.identity != trait) continue;
                    const bool enabled = item.forwarded || implementationEnabled(item.implementation, owner);
                    if (before != traitCycleFailures) return cycle();
                    if (beforeQueries != traitQueryFailures || beforeDup != dupCycleFailures) return {nullptr, true};
                    if (!enabled) continue;
                    if (item.invalidForwardingForm) {
                        const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(item.implementation));
                        rejectForwardingForm(item.implementation, impl.forwarding);
                        ++traitQueryFailures;
                        explainFailure();
                        return {nullptr, true};
                    }
                    if (selected) {
                        ++traitQueryFailures;
                        if (firstPointerForwardingOverlap(owner, *selected, item) && traitQueryErrors.emplace(key, at).second)
                            fail(at, "type.duplicate-implementation", "Both implementations cover this concrete type.", {},
                                {{selected->at, "First implementation"}, {item.at, "Second implementation"}});
                        explainFailure();
                        return {nullptr, true};
                    }
                    selected = &item;
                }
                if (before != traitCycleFailures) return cycle();
                if (beforeQueries != traitQueryFailures || beforeDup != dupCycleFailures) return {nullptr, true};
                if (selected && !selected->forwarded && !selected->pointerForwarded && !collectingImplementations
                    && forwardingTraitDeclarations.contains(*result.table[selected->identity].declaration))
                    pendingPointerDefaults.push_back({owner, *selected, at});
                return {selected};
            }();
            if (query.value) checker().requireIteratorImplementation(owner);
            if (outermost) {
                activeTraitQueries.erase(key);
                finishPointerDefaults();
            }
            return query;
        }

        inline ID traitSignature(DeclarationRef ref, ID owner, std::optional<ID> trait, const std::vector<ID>& arguments = {}, TypedExpression* call = nullptr) {
            const auto& syntax = syntaxOf(ref);
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            const auto* op = std::get_if<OperatorDecl>(&syntax);
            const auto returns = fn ? std::optional{fn->result} : op->result ? op->result : op->operation.conversion;
            if (!returns) return deferred;
            const auto& params = fn ? fn->comptimeParameters : op->comptimeParameters;
            FunctionInstance frame{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, {}, {}, {}};
            frame.owner = owner;
            frame.trait = trait;
            auto* caller = std::exchange(current, &frame);
            auto scope = std::exchange(local, {});
            if (params) for (std::size_t i = 0; i < params->items.size() && i < arguments.size(); ++i)
                    bind(params->items[i].name, fixedType(arguments[i]));
            auto sig = signature(ref.file, *returns, fn ? fn->parameters : op->parameters, TypeForm::Closure, owner);
            if (fn && call && sig.index > inferred.index) {
                call->traitDefaults.clear();
                const auto& parts = result.table[sig].parts;
                for (std::size_t i = 0; i < fn->parameters.items.size(); ++i) {
                    const auto& p = fn->parameters.items[i];
                    if (p.defaults.empty()) continue;
                    const auto actual = parts[i + 1];
                    const auto value = checker().checkDefault(ref.file, p.defaults.front(), {actual, p.type ? writtenPattern(ref.file, *p.type, actual) : ownerPattern(owner)});
                    if (value == error) sig = error;
                    else if (value.index > inferred.index) call->traitDefaults.emplace_back(i, value);
                }
            }
            current = caller;
            local = std::move(scope);
            return sig;
        }

        inline ID requirementType(DeclarationRef field, ID owner, ID trait) {
            FunctionInstance frame{ast(field.file).decls[field.declaration.index].source, field.declaration, {}, {}, {}};
            frame.owner = owner;
            frame.trait = trait;
            auto* caller = std::exchange(current, &frame);
            auto scope = std::exchange(local, {});
            const auto written = std::get<FieldRequirementDecl>(syntaxOf(field)).type;
            const auto id = type(field.file, written);
            checker().checkVoidStorage(field.file, written, id, "field");
            current = caller;
            local = std::move(scope);
            return id;
        }

        // Self has the trait's capabilities even when its representation is already known.
        inline ID traitSelf(ID trait) {
            return result.table.intern({TypeForm::TraitSelf, "type(self)", {trait}});
        }

        inline ID runtimeType(ID type) {
            if (!current || !current->defaultMethod || validatingDefault()) return type;
            return substitute(GenericFunction{{}, {traitSelf(*current->trait)}}, type, {*current->owner});
        }

        inline void defaultBody(DeclarationRef method, const std::vector<ID>& arguments) {
            if (!checksBody(method)) return;
            const auto trait = *current->trait;
            auto sig = traitSignature(method, traitSelf(trait), trait, arguments);
            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(method)); fn && runtimePacks(fn->parameters)) {
                if (current->signature.index <= inferred.index) return;
                auto shape = result.table[current->signature];
                if (!fn->parameters.items.empty() && fn->parameters.items.front().receiver)
                    shape.parts[1] = bindingType(traitSelf(trait), fn->parameters.items.front().mutableReceiver);
                sig = result.table.intern(std::move(shape));
            }
            if (sig.index <= inferred.index) return;
            const auto& params = methodParameters(method);
            if (params)
                for (std::size_t i = 0; i < params->items.size() && i < arguments.size(); ++i) bind(params->items[i].name, fixedType(arguments[i]));
            const auto& parts = result.table[sig].parts;
            if (const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(method))) checker().callableBody(method.file, *fn, parts);
            else checker().callableBody(method.file, operatorDecl(method), parts);
        }

        std::map<Site, ID> defaultTraits;

        inline void validateDefaults() {
            for (const auto& [site, members] : traits) {
                const DeclarationRef ref{site.first, DeclID{site.second}};
                auto trait = declarationType(ref);
                if (trait == deferred) {
                    const auto pattern = traitParameters.find(site);
                    const auto& decl = std::get<TraitDecl>(syntaxOf(ref));
                    if (pattern == traitParameters.end() || !decl.name) continue;
                    // Keep the trait arguments symbolic so its member signatures
                    // remain visible in a default body checked at the definition.
                    trait = result.table.intern({TypeForm::Trait, std::string(interner.text(decl.name->symbol)), pattern->second.parameters, {}, site});
                }
                const auto check = [&](DeclarationRef method) {
                    const auto& node = ast(method.file).decls[method.declaration.index];
                    const auto* fn = std::get_if<FunctionDecl>(&node.syntax);
                    if (fn && !fn->body) return;
                    defaultTraits.emplace(Site{method.file, method.declaration.index}, trait);
                    if (dependsOnParameter(node.source)) return;
                    FunctionInstance frame{node.source, method.declaration, {}, {}, {}};
                    frame.owner = traitSelf(trait);
                    frame.trait = trait;
                    frame.defaultMethod = true;
                    current = &frame;
                    defaultBody(method, {});
                    current = nullptr;
                    local = {};
                };
                for (const auto& [name, member] : members.names)
                    if (member.kind == "method") check(*identityOf(member));
                for (auto op : members.operators) if (operatorDecl(op).body) check(op);
            }
        }

        // Materialize the already checked body for MIR. Member choices are never
        // looked up on the concrete type, including for indirect uses of self.
        inline void specializeDefault(FunctionInstance& instance) {
            const auto& ops = traits.at(*result.table[*instance.trait].declaration).operators;
            const auto* impl = implementation(*instance.owner, *instance.trait, instance.callSite.value_or(instance.source)).value;
            for (auto& binding : instance.declarations) binding.type = runtimeType(binding.type);
            for (auto& [id, stmt] : instance.statements) {
                stmt.type = runtimeType(stmt.type);
                if (stmt.iterator) stmt.iterator = runtimeType(*stmt.iterator);
                for (auto& part : stmt.itemConversions) part.target = runtimeType(part.target);
            }
            for (auto& [id, expr] : instance.expressions) {
                expr.type = runtimeType(expr.type);
                expr.expected = runtimeType(expr.expected);
                if (expr.layoutType) expr.layoutType = runtimeType(*expr.layoutType);
                if (expr.unwrapBindingPayload) expr.unwrapBindingPayload = runtimeType(*expr.unwrapBindingPayload);
                if (expr.traitOwner) expr.traitOwner = runtimeType(*expr.traitOwner);
                if (expr.trait) expr.trait = runtimeType(*expr.trait);
                if (expr.sliceEndTrait) expr.sliceEndTrait = runtimeType(*expr.sliceEndTrait);
                if (expr.pathOwner) expr.pathOwner = runtimeType(*expr.pathOwner);
                if (expr.constantValue) expr.constantValue = runtimeType(*expr.constantValue);
                for (auto& part : expr.conversions) part.target = runtimeType(part.target);
                for (auto& [offset, shorthand] : expr.shorthands) {
                    shorthand.type = runtimeType(shorthand.type);
                    for (auto& part : shorthand.conversions) part.target = runtimeType(part.target);
                }
                for (auto& pattern : expr.patterns) pattern.payload = runtimeType(pattern.payload);
                const auto bindOperator = [&](std::optional<DeclarationRef>& op, std::optional<std::size_t>& selected) {
                    if (!impl || !op || selected || !std::ranges::any_of(ops, [&](auto candidate) { return candidate == *op; })) return;
                    const auto target = traitMethod(*instance.owner, *impl, *op, ast(instance.source.file).exprs[id].source);
                    if (!target) return;
                    op = target->declaration;
                    // Different instantiations of one trait may share an operator declaration and owner.
                    selected = target->instance;
                };
                bindOperator(expr.target, expr.instance);
                bindOperator(expr.sliceEndOperator, expr.sliceEndInstance);
                bindOperator(expr.equalityOperator, expr.equalityInstance);
                bindOperator(expr.iterationOperator, expr.iterationInstance);
            }
        }

        struct SignatureParameter {
            ID type;
            std::size_t slot;
            bool pack = false;
            bool ownerSized = false;
        };

        inline std::vector<SignatureParameter> signatureParameters(const Parameters& params, ID signature,
            const std::vector<ID>& methodParameters = {}) {
            const auto& table = result.table;
            const auto& parts = table[signature].parts;
            std::vector<SignatureParameter> parameters;
            if (parts.size() != params.items.size() + 1) return parameters;
            const GenericFunction generic;
            const ComptimeParameterList empty{};
            const Deduction deduction{empty, generic};
            for (std::size_t slot = 0; slot < params.items.size(); ++slot) {
                const auto type = parts[slot + 1];
                if (!params.items[slot].pack) {
                    parameters.push_back({type, slot});
                    continue;
                }
                const auto written = table.valueType(type);
                const auto pack = checker().runtimePack(written, generic, true);
                const auto length = pack.length(table, deduction);
                const auto bound = [&](ID element) { return bindingType(element, table[type].form == TypeForm::Mutable); };
                if (length && std::ranges::all_of(pack.sources, [&](const auto& source) {
                    return source.length(table, deduction) == length;
                })) {
                    for (std::size_t i = 0; i < *length; ++i)
                        parameters.push_back({bound(checker().instantiatedRuntimeElement(pack, written, i, *length, {})), slot});
                    continue;
                }
                const bool ownerSized = std::ranges::any_of(pack.sources, [&](const auto& source) {
                    return source.remainder && std::ranges::find(methodParameters, *source.remainder) == methodParameters.end();
                });
                // A source can have fixed ends even when its middle has no
                // length yet. Keep the selected element type around that middle.
                if (pack.sources.size() == 1 && pack.sources.front().remainder && !pack.calculationBoundary) {
                    const auto& source = pack.sources.front();
                    const auto project = [&](ID element) {
                        return bound(checker().projectRuntimePack(pack, written, [&](const auto&) { return element; }));
                    };
                    for (const auto element : source.fixed | std::views::take(source.prefix))
                        parameters.push_back({project(element), slot});
                    auto selection = source.selection;
                    if (selection == written) selection = *source.remainder;
                    else if (!source.fixed.empty()) {
                        auto marker = table[selection];
                        marker.runtimePackSource = source.remainder;
                        selection = result.table.intern(std::move(marker));
                    }
                    parameters.push_back({project(selection), slot, true, ownerSized});
                    for (const auto element : source.fixed | std::views::drop(source.prefix))
                        parameters.push_back({project(element), slot});
                } else parameters.push_back({type, slot, true, ownerSized});
            }
            return parameters;
        }

        inline std::optional<TraitTarget> traitMethod(
            ID owner,
            const ImplementedTrait& impl,
            DeclarationRef requirement,
            SourceRange at,
            const std::vector<ID>& args = {},
            ID concreteSignature = deferred,
            const std::vector<std::size_t>& parameterSlots = {}
        ) {
            owner = result.table.valueType(owner);
            if (rejectedTypes.contains(impl.identity) || rejectedTypes.contains(owner)) {
                explainFailure();
                return {};
            }
            if (methodEnabled(requirement, owner, impl.identity, args) == false) {
                fail(at, "type.declaration-condition", "This trait member's declaration condition is false for the selected arguments.");
                return {};
            }
            const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(requirement));
            auto ref = requirement;
            if (fn) {
                if (!fn->name) return {};
                const auto found = impl.methods.find(fn->name->symbol);
                if (found != impl.methods.end()) ref = found->second;
                else if (!fn->body && !impl.forwarded && !impl.pointerForwarded) return {};
            }
            else if (!impl.forwarded) {
                const auto found = implementingOperator(requirement, owner, impl);
                if (found) ref = *found;
                else if (!operatorDecl(requirement).body) return {};
            }
            const auto& params = methodParameters(ref);
            if ((params ? params->items.size() : 0) != args.size()) return {};
            const auto* definition = ref != requirement && fn ? &std::get<FunctionDecl>(syntaxOf(ref)) : nullptr;
            const bool definitionPacked = definition && runtimePacks(definition->parameters);
            const auto sig = concreteSignature != deferred ? concreteSignature
                : traitSignature(definitionPacked ? requirement : ref, owner, impl.identity, args);
            if (sig.index <= inferred.index) return {};
            std::vector<std::size_t> implementationSlots;
            // With only one pack in the same position, the signature determines
            // every slot on both sides from the same count.
            const bool sharedSlots = definitionPacked && std::ranges::count(fn->parameters.items, true, &Parameter::pack) == 1
                && std::ranges::equal(fn->parameters.items, definition->parameters.items, [](const Parameter& a, const Parameter& b) {
                    return a.pack == b.pack && !a.expansion && !b.expansion;
                });
            if (definitionPacked && !sharedSlots) {
                const auto written = traitSignature(ref, owner, impl.identity, args);
                if (written.index <= inferred.index) return {};
                const auto parameters = signatureParameters(definition->parameters, written);
                const auto expected = signatureParameters(fn->parameters, traitSignature(requirement, owner, impl.identity, args));
                if (parameters.size() != expected.size()) return {};
                for (std::size_t i = 0; i < parameters.size(); ++i) {
                    const auto& param = parameters[i];
                    if (param.pack != expected[i].pack) return {};
                    if (param.pack) {
                        const auto count = std::ranges::count(parameterSlots, expected[i].slot);
                        implementationSlots.insert(implementationSlots.end(), count, param.slot);
                    } else implementationSlots.push_back(param.slot);
                }
                if (implementationSlots.size() + 1 != result.table[sig].parts.size()) return {};
            }
            std::vector<ID> key{owner, impl.identity};
            key.insert(key.end(), args.begin(), args.end());
            auto id = checker().functionInstance(at, ref, key, sig, owner, definition && !sharedSlots ? implementationSlots : parameterSlots);
            if (!id) return {};
            auto& instance = result.instances[*id];
            instance.trait = impl.identity;
            instance.defaultMethod = ref == requirement;
            if (fn) {
                instance.traitRequirement = requirement;
                if (definition) instance.traitParameterSlots = parameterSlots;
            }
            if (fn && impl.pointerForwarded && checker().dispatchRestriction(requirement).empty()) {
                instance.defaultMethod = false;
                const auto dispatched = dispatchSignature(sig, impl.identity, fn->parameters.items.front().mutableReceiver);
                const auto slot = runtimePacks(fn->parameters)
                    ? checker().packedDispatchSlot(impl.identity, requirement, dispatched, parameterSlots, at)
                    : static_cast<std::size_t>(std::ranges::find(checker().dispatchLayout(impl.identity).slots, requirement)
                        - checker().dispatchLayout(impl.identity).slots.begin());
                result.pointerForwarding.insert_or_assign(*id, ProgramTypes::PointerForwarding{slot, dispatched});
            }
            if (impl.forwarded && !result.forwarding.contains(*id)) {
                auto& targets = result.forwarding[*id];
                for (auto block : membersOf(owner)->blocks) {
                    const auto& en = std::get<EnumDecl>(syntaxOf(block));
                    for (const auto& item : en.body.variants) {
                        const auto* variant = std::get_if<Variant>(&item);
                        if (!variant || !variant->name) continue;
                        auto& target = targets.emplace_back();
                        if (!variant->payload) continue;
                        const auto payload = specializeType(owner, type(block.file, *variant->payload));
                        if (const auto* implementation = this->implementation(payload, impl.identity, variant->at.source).value) {
                            const auto signature = fn && concreteSignature != deferred && runtimePacks(fn->parameters)
                                ? dispatchSignature(concreteSignature, payload, fn->parameters.items.front().mutableReceiver) : deferred;
                            target = traitMethod(payload, *implementation, requirement, at, args, signature, parameterSlots);
                        }
                    }
                }
            }
            return TraitTarget{ref, *id};
        }

        inline std::optional<DeclarationRef> implementingOperator(DeclarationRef requirement, ID owner, const ImplementedTrait& impl) {
            const auto& op = operatorDecl(requirement);
            const auto name = op.operation.spelling ? interner.text(*op.operation.spelling) : std::string_view{};
            const auto receiver = !op.parameters.items.empty() && op.parameters.items.front().receiver ? 0u : 1u;
            const auto conversion = op.operation.conversion ? checker().conversionTarget(requirement, owner, impl.identity) : deferred;
            return checker().findOperator(impl.operators, name, op.parameters.items.size(), receiver, conversion, owner, impl.identity);
        }

        inline std::optional<GenericFunction> methodPattern(DeclarationRef ref) {
            const auto& params = methodParameters(ref);
            if (!params) return GenericFunction{};
            return parameterPattern({ref.file, ref.declaration.index}, *params);
        }

        inline std::optional<bool> methodEnabled(DeclarationRef method, ID owner, ID trait, const std::vector<ID>& args = {}) {
            const auto& syntax = syntaxOf(method);
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            const auto& condition = fn ? fn->condition : std::get<OperatorDecl>(syntax).condition;
            if (!condition) return true;
            const auto& params = methodParameters(method);
            if (params && args.size() < params->items.size()) {
                const auto at = ast(method.file).exprs[condition->expression.index].source;
                for (const auto& parameter : params->items) {
                    if (!parameter.name) continue;
                    if (std::ranges::any_of(names.at(method.file).uses, [&](const NameUse& use) {
                        return use.target.binding == parameter.name->at.source && use.range.begin >= at.begin && use.range.end <= at.end;
                    })) return {};
                }
            }
            return evaluateCondition(method, condition->expression, owner, params, args, trait).value;
        }

        inline bool definitionMethodEnabled(DeclarationRef method, ID owner, ID trait) {
            const auto& syntax = syntaxOf(method);
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            const auto& condition = fn ? fn->condition : std::get<OperatorDecl>(syntax).condition;
            if (!condition) return true;
            const auto at = ast(method.file).exprs[condition->expression.index].source;
            if (!concreteType(trait) && dependsOnParameter(at)) return false;
            if (std::ranges::any_of(names.at(method.file).uses, [&](const NameUse& name) {
                return name.target.kind == "receiver" && at.begin <= name.range.begin && name.range.end <= at.end;
            })) return false;
            return methodEnabled(method, owner, trait) == true;
        }

        template<typename Callable>
        inline auto contractPaths(const Callable& callable) const {
            std::set<std::pair<std::size_t, std::vector<std::size_t>>> paths;
            if (callable.contracts) for (const auto& contract : callable.contracts->items) {
                if (contract.path.empty()) continue;
                const auto slot = std::ranges::find_if(callable.parameters.items, [&](const auto& p) {
                    return p.name && p.name->symbol == contract.path.front().symbol;
                });
                if (slot == callable.parameters.items.end()) continue;
                std::vector<std::size_t> path;
                for (const auto& item : contract.path | std::views::drop(1)) path.push_back(item.symbol.index);
                paths.emplace(static_cast<std::size_t>(slot - callable.parameters.items.begin()), std::move(path));
            }
            return paths;
        }

        inline bool matchingSignature(DeclarationRef requirement, DeclarationRef definition, ID owner, ID trait, bool independentOnly = false) {
            std::vector<std::pair<SourceRange, SourceRange>> listBoundaries;
            const auto sameSyntax = [&](const DependentExpression& a, const DependentExpression& b, const auto& compare) {
                if (a.kind != b.kind) return false;
                const auto range = [&](const DependentExpression& value) {
                    using Kind = DependentExpression::Kind;
                    return operandRange(value.file, value.kind == Kind::Type ? TypeOrExpr{TypeID{value.node}} : TypeOrExpr{ExprID{value.node}});
                };
                const auto first = range(a);
                const auto second = range(b);
                const auto source = [&](SourceRange at) {
                    return SourceFile{at.file, {}, std::string(index.files.at(at.file)->sourceBytes.substr(at.begin, at.end - at.begin))};
                };
                const auto left = source(first);
                const auto right = source(second);
                const auto lexedLeft = detail::Scanner(left).scan();
                const auto lexedRight = detail::Scanner(right).scan();
                const auto uses = [&](SourceRange at) {
                    std::map<std::size_t, const NameUse*> result;
                    for (const auto& name : names.at(at.file).uses)
                        if (name.range.begin >= at.begin && name.range.end <= at.end && name.range.begin < at.end)
                            result.try_emplace(name.range.begin - at.begin, &name);
                    return result;
                };
                const auto leftUses = uses(first);
                const auto rightUses = uses(second);
                const auto selection = [&](const NameUse& l, const NameUse& r) {
                    if (l.expansion.has_value() != r.expansion.has_value()) return false;
                    if (!l.expansion) return true;
                    const auto boundary = [&](const auto& pair) { return pair.first == *l.expansion && pair.second == *r.expansion; };
                    if (std::ranges::any_of(listBoundaries, boundary)) return true;
                    if (l.expansion->begin < first.begin || r.expansion->begin < second.begin) return false;
                    // Within this expression, the corresponding expansion must
                    // start at the same token, regardless of whitespace.
                    const auto ordinal = [](const auto& lexed, SourceRange span, SourceRange expansion) {
                        return std::ranges::lower_bound(lexed.tokens, expansion.begin - span.begin, {},
                            [](const Token& token) { return token.range.begin; }) - lexed.tokens.begin();
                    };
                    return ordinal(lexedLeft, first, *l.expansion) == ordinal(lexedRight, second, *r.expansion);
                };
                return std::ranges::equal(lexedLeft.tokens, lexedRight.tokens, [&](const Token& l, const Token& r) {
                    if (l.kind != r.kind) return false;
                    const auto lUse = leftUses.find(l.range.begin);
                    const auto rUse = rightUses.find(r.range.begin);
                    if ((lUse == leftUses.end()) != (rUse == rightUses.end())) return false;
                    if (lUse != leftUses.end()) {
                        const auto& ln = *lUse->second;
                        const auto& rn = *rUse->second;
                        if (ln.target.binding.has_value() != rn.target.binding.has_value()) return false;
                        if (ln.target.binding) {
                            const auto& ls = *ln.target.binding;
                            const auto& rs = *rn.target.binding;
                            const auto lb = a.bindings.find({ls.file, ls.begin});
                            const auto rb = b.bindings.find({rs.file, rs.begin});
                            if (lb != a.bindings.end() && rb != b.bindings.end())
                                return selection(ln, rn) && compare(lb->second, rb->second);
                            if (ls != rs) return false;
                        }
                        if (ln.target.identity != rn.target.identity) return false;
                    }
                    return left.bytes().substr(l.range.begin, l.range.end - l.range.begin)
                        == right.bytes().substr(r.range.begin, r.range.end - r.range.begin);
                });
            };
            const auto equivalent = [&](this const auto& compare, ID want, ID got) -> bool {
                if (want == got) return true;
                const auto& a = result.table[want];
                const auto& b = result.table[got];
                if (a.form != b.form) return false;
                const auto same = [&](ID first, ID second) { return compare(first, second); };
                if (a.form == TypeForm::Pack && (a.dependentExpression || b.dependentExpression)) {
                    if (!a.dependentExpression || !b.dependentExpression) return false;
                    listBoundaries.emplace_back(a.dependentExpression->elementSite, b.dependentExpression->elementSite);
                    const auto equivalent = std::ranges::equal(a.parts, b.parts, same)
                        && (a.parts.front().index > inferred.index || sameSyntax(*a.dependentExpression, *b.dependentExpression, same));
                    listBoundaries.pop_back();
                    return equivalent;
                }
                if (a.runtimePackSource || b.runtimePackSource) {
                    if (!a.runtimePackSource || !b.runtimePackSource || a.packSite.has_value() != b.packSite.has_value()) return false;
                    const auto matches = [&](const auto& boundary) { return boundary.first == *a.packSite && boundary.second == *b.packSite; };
                    return (!a.packSite || std::ranges::any_of(listBoundaries, matches))
                        && compare(*a.runtimePackSource, *b.runtimePackSource) && std::ranges::equal(a.parts, b.parts, same);
                }
                if (a.form == TypeForm::DependentType) {
                    const auto& from = *a.dependentExpression;
                    const auto& to = *b.dependentExpression;
                    if (from.reflectionSpace || to.reflectionSpace)
                        return a.name == b.name && from.reflectionSpace == to.reflectionSpace && compare(a.parts.front(), b.parts.front());
                    if (from.kind == DependentExpression::Kind::Type || from.kind == DependentExpression::Kind::TypePath)
                        if (from.elementSite.end && to.elementSite.end) return sameSyntax(from, to, same);
                    return false;
                }
                if (a.name != b.name) return false;
                if (a.parts.empty() && a.captures.empty()) return false;
                if (!std::ranges::equal(a.parts, b.parts, same) || !std::ranges::equal(a.captures, b.captures, same)) return false;
                auto normalized = b;
                normalized.parts = a.parts;
                normalized.captures = a.captures;
                if (!listBoundaries.empty()) {
                    if (a.form == TypeForm::PackElement) normalized.packSite = a.packSite;
                    if (a.lengthParameter && b.lengthParameter && compare(*a.lengthParameter, *b.lengthParameter))
                        normalized.lengthParameter = a.lengthParameter;
                    if (a.dependentExpression && b.dependentExpression
                        && a.dependentExpression->kind == DependentExpression::Kind::Value
                        && b.dependentExpression->kind == DependentExpression::Kind::Value
                        && sameSyntax(*a.dependentExpression, *b.dependentExpression, same))
                        normalized.dependentExpression = a.dependentExpression;
                }
                return a == normalized;
            };
            const auto matches = [&](ID want, ID got) {
                return equivalent(want, got) || (independentOnly && (!concreteType(want) || !concreteType(got)));
            };
            const auto& declared = methodParameters(requirement);
            const auto& supplied = methodParameters(definition);
            if (declared.has_value() != supplied.has_value()) return false;
            if (declared && declared->items.size() != supplied->items.size()) return false;
            const auto expected = methodPattern(requirement);
            const auto actual = methodPattern(definition);
            if (!expected || !actual) return true; // Parameter packs are checked when pack expansion is available.
            if (declared) for (std::size_t i = 0; i < declared->items.size(); ++i) {
                const auto& a = declared->items[i];
                const auto& b = supplied->items[i];
                if (a.category != b.category || a.constraint.has_value() != b.constraint.has_value() || a.pack != b.pack) return false;
                if (!a.constraint) continue;
                auto want = type(requirement.file, *a.constraint);
                const auto& shape = result.table[trait];
                if (!shape.parts.empty()) want = substitute(traitParameters.at(*shape.declaration), want, shape.parts);
                const auto got = specializeType(owner, type(definition.file, *b.constraint));
                // Compare dependent constraints after renaming the method parameters by position.
                if (!matches(want, substitute(*actual, got, expected->parameters))) return false;
            }
            const auto want = traitSignature(requirement, owner, trait, expected->parameters);
            const auto got = traitSignature(definition, owner, trait, expected->parameters);
            const auto& a = result.table[want];
            const auto& b = result.table[got];
            const auto* required = std::get_if<FunctionDecl>(&syntaxOf(requirement));
            if (!required) {
                if (equivalent(want, got)) return true;
                if (!independentOnly) return false;
                if (a.form != TypeForm::Closure || b.form != TypeForm::Closure) return true;
                return a.transfers == b.transfers && std::ranges::equal(a.parts, b.parts, matches);
            }
            const auto& provided = std::get<FunctionDecl>(syntaxOf(definition));
            const auto& left = required->parameters.items;
            const auto& right = provided.parameters.items;
            const auto markers = [](const Parameter& first, const Parameter& second) {
                return first.receiver == second.receiver && first.transfer == second.transfer
                    && (!first.receiver || first.transfer || first.mutableReceiver == second.mutableReceiver);
            };
            const auto leftPaths = contractPaths(*required);
            const auto rightPaths = contractPaths(provided);
            const bool sameLayout = std::ranges::equal(left, right, [&](const auto& first, const auto& second) {
                return first.pack == second.pack && markers(first, second);
            }) && leftPaths == rightPaths;
            if (sameLayout) {
                for (std::size_t i = 0; i < left.size(); ++i)
                    if (left[i].pack) listBoundaries.emplace_back(left[i].at.source, right[i].at.source);
                if (equivalent(want, got)) return true;
                listBoundaries.clear();
            }
            if (a.form != TypeForm::Closure || b.form != TypeForm::Closure) return sameLayout && independentOnly;
            if (a.parts.size() != left.size() + 1 || b.parts.size() != right.size() + 1)
                return sameLayout && independentOnly && a.transfers == b.transfers && std::ranges::equal(a.parts, b.parts, matches);
            const auto first = signatureParameters(required->parameters, want, expected->parameters);
            const auto second = signatureParameters(provided.parameters, got, expected->parameters);
            const auto compareParameter = [&](const SignatureParameter& p, const SignatureParameter& q) {
                if (p.pack != q.pack || p.ownerSized != q.ownerSized || !markers(left[p.slot], right[q.slot])) return false;
                // Non-owning mutability is observable even for dependent types.
                if ((result.table[p.type].form == TypeForm::Mutable) != (result.table[q.type].form == TypeForm::Mutable)) return false;
                const auto fields = [](const auto& paths, std::size_t slot) {
                    return std::ranges::subrange(paths.lower_bound({slot, {}}), paths.lower_bound({slot + 1, {}}))
                        | std::views::transform([](const auto& path) -> const auto& { return path.second; });
                };
                if (!std::ranges::equal(fields(leftPaths, p.slot), fields(rightPaths, q.slot))) return false;
                if (p.pack) listBoundaries.emplace_back(left[p.slot].at.source, right[q.slot].at.source);
                const bool match = matches(p.type, q.type);
                if (p.pack) listBoundaries.pop_back();
                return match;
            };
            if (!matches(a.parts.front(), b.parts.front())) return false;
            if (std::ranges::equal(first, second, compareParameter)) return true;
            if (!independentOnly) return false;
            const auto ownerSized = &SignatureParameter::ownerSized;
            const auto firstUnknown = std::ranges::find_if(first, ownerSized);
            const auto secondUnknown = std::ranges::find_if(second, ownerSized);
            if (firstUnknown == first.end() && secondUnknown == second.end()) return false;
            if (firstUnknown == first.end() && std::ranges::count(second, false, ownerSized) > std::ssize(first)) return false;
            if (secondUnknown == second.end() && std::ranges::count(first, false, ownerSized) > std::ssize(second)) return false;
            // Until the owner is instantiated, compare the positions that
            // cannot move and require the same caller-sized packs.
            const auto prefix = std::min(firstUnknown - first.begin(), secondUnknown - second.begin());
            if (!std::ranges::equal(first | std::views::take(prefix), second | std::views::take(prefix), compareParameter)) return false;
            const auto tail = std::min(std::ranges::find_if(first | std::views::reverse, ownerSized) - first.rbegin(),
                std::ranges::find_if(second | std::views::reverse, ownerSized) - second.rbegin());
            if (!std::ranges::equal(first | std::views::reverse | std::views::take(tail),
                second | std::views::reverse | std::views::take(tail), compareParameter)) return false;
            const auto callerSized = [](const SignatureParameter& part) { return part.pack && !part.ownerSized; };
            return std::ranges::equal(first | std::views::filter(callerSized), second | std::views::filter(callerSized), compareParameter);
        }
    };
} // namespace AOO::Frontend