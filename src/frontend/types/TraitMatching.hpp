#pragma once

#include "TypeExpressions.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct TraitMatching : TypeExpressions<TypeChecker> {
        using TypeExpressions<TypeChecker>::TypeExpressions;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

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
            for (const auto& module : index.graph.modules) for (auto ref : module.implementations) {
                const auto& impl = std::get<TraitImplementationDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                if (impl.target && type(ref.file, *impl.target) == owner) return true;
            }
            return false;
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
            if (alias && alias->parameters) {
                auto& definition = typeAlias(declaration, *alias->parameters);
                if (!definition.parameters) return true;
                auto expanded = *definition.parameters;
                expanded.signature = aliasTarget(declaration, *alias, definition, expanded.parameters, args->at.source);
                if (expanded.signature.index <= inferred.index) return true;
                const auto& targetType = result.table[expanded.signature];
                if (targetType.form != TypeForm::Nominal || targetType.parts.empty() || !targetType.declaration) {
                    fail(args->at.source, "type.trait-target", "A generic implementation must target a parametric type.");
                    return true;
                }
                if (!bindImplementationParameters(ref, *args, expanded)) return true;
                aliasedImplementations[*targetType.declaration].emplace_back(ref, std::move(expanded), &*alias->parameters);
                implementationBodies[*targetType.declaration].push_back(std::get<TraitImplementationDecl>(syntaxOf(ref)).body.at.source);
                return true;
            }
            else {
                if (pattern == typeParameters.end() || !bindImplementationParameters(ref, *args, pattern->second)) return true;
                genericImplementations[site].push_back(ref);
            }
            implementationBodies[site].push_back(std::get<TraitImplementationDecl>(syntaxOf(ref)).body.at.source);
            return true;
        }

        inline bool implementationEnabled(DeclarationRef ref, ID owner) {
            const auto& impl = std::get<TraitImplementationDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
            if (!impl.condition) return true;
            const auto answer = evaluateCondition(ref, impl.condition->expression, result.table.valueType(owner), {}, {});
            markBranch(impl.body.at.source, answer.value_or(false));
            if (!answer) {
                const auto at = impl.condition->at.source;
                if (conditionErrors.emplace(at.file, at.begin, at.file, at.begin).second)
                    fail(at, "type.declaration-condition", "A trait implementation condition must be known at compile time.");
            }
            return answer.value_or(false);
        }

        inline void collectTraits() {
            for (const auto& [file, input] : index.files) {
                for (std::size_t i = 0; i < input->ast.decls.size(); ++i) {
                    const auto& syntax = input->ast.decls[i].syntax;
                    const Site site{file, i};
                    if (const auto* trait = std::get_if<TraitDecl>(&syntax)) {
                        checkTraitNames(file, trait->body);
                        auto& members = traits[site];
                        members.enumeration = true; // Like an enum, a trait has public members by default.
                        members.typeBodies.push_back(trait->body.at.source);
                        NameIndex::addMembers(members, input->ast, trait->body.members);
                        if (trait->parameters) collectParameters(site, *trait->parameters, traitParameters);
                    }
                    else if (const auto* impl = std::get_if<TraitImplementationDecl>(&syntax)) {
                        checkTraitNames(file, impl->body);
                        const auto check = [&](const auto& fn) {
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
            if (pattern == traitParameters.end()) return deferred;
            std::vector<ID> values(params->items.size(), deferred);
            std::vector<bool> supplied(values.size());
            if (auto issue = checker().explicitArguments(file, args, *params, pattern->second, values, supplied)) return *issue;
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

        inline bool satisfies(ID owner, ID constraint) {
            owner = result.table.valueType(owner);
            constraint = result.table.valueType(constraint);
            const auto& shape = result.table[constraint];
            if (shape.form == TypeForm::TraitCombination) {
                const auto a = satisfies(owner, shape.parts[0]);
                if (shape.parts.size() == 1) return a;
                return shape.name == "|" ? a || satisfies(owner, shape.parts[1]) : a && satisfies(owner, shape.parts[1]);
            }
            if (shape.form == TypeForm::Function) {
                const auto& actual = result.table[owner];
                return (actual.form == TypeForm::Closure || actual.form == TypeForm::Function)
                    && actual.parts == shape.parts
                    && actual.transfers == shape.transfers;
            }
            if (shape.form != TypeForm::Trait) return constraint == owner;
            if (result.table[owner].form == TypeForm::TraitSelf) return result.table[owner].parts.front() == constraint;
            return implementation(owner, constraint) != nullptr;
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
                for (const auto arg : elements) {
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
                        if (!concreteType(constraint) || satisfies(arg, constraint)) continue;
                    }
                    else continue;
                    argumentFailure(at, {&param, arg}, pending);
                    return false;
                }
            }
            return true;
        }

        inline ID traitQuery(FileID file, ExprID id, const TraitQueryExpr& query, ExpressionUse context) {
            auto constraint = traitOperand(file, query.trait);
            auto& info = record(file, id);
            ID owner = deferred;
            if (const auto* expr = std::get_if<ExprID>(&query.subject); expr && !checker().namesType(file, *expr)) {
                owner = checker().expression(file, *expr, fixedType(deferred), false, context == ExpressionUse::Projection ? context : ExpressionUse::Value);
                info.traitReceiver = *expr;
            }
            else owner = typeArgument(file, query.subject);
            if (owner == error || constraint == error) return error;
            if (!concreteType(constraint) || !concreteType(owner)) return deferred;
            const auto isTrait = [&](ID value) {
                const auto form = result.table[value].form;
                return form == TypeForm::Trait || form == TypeForm::TraitCombination;
            };
            if (isTrait(owner) && !isTrait(constraint)) std::swap(owner, constraint);
            owner = result.table.valueType(owner);
            // Queries inspect the implementing type, but the receiver and the
            // method signature keep the abstract self type of the default body.
            if (!validatingDefault() || result.table[owner].form != TypeForm::TraitSelf)
                info.constantBits = satisfies(runtimeType(owner), runtimeType(constraint));
            if (result.table[constraint].form != TypeForm::Trait) return result.table.primitive("bool");
            return result.table.intern({TypeForm::TraitImplementation, "trait implementation", {owner, constraint}, {}, result.table[constraint].declaration});
        }

        inline void indexOutOfLineImplementation(DeclarationRef ref, TypeID target) {
            const auto& nodes = ast(ref.file).types;
            const auto* syntax = &nodes[target.index].syntax;
            while (const auto* group = std::get_if<GroupType>(syntax)) syntax = &nodes[group->type.index].syntax;
            const auto* qualifier = std::get_if<QualifierType>(syntax);
            const auto writtenMutable = qualifier && interner.text(qualifier->qualifier) == "!";
            if (!writtenMutable && collectGenericImplementation(ref, target)) return;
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
            indexImplementation(ref, owner);
        }

        inline void indexImplementation(DeclarationRef ref, ID owner, bool specialized = false, const GenericFunction* pattern = nullptr, const std::vector<ID>& arguments = {}) {
            if (!concreteType(owner)) return;
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            if (impl.trait.empty() || !impl.trait.back().name) return;
            const auto& segment = impl.trait.back();
            const auto at = segment.name->at.source;
            const auto& uses = names.at(ref.file).uses;
            const auto name = std::ranges::find_if(uses, [&](const NameUse& u) { return u.range.begin == at.begin && identityOf(u.target); });
            if (name == uses.end()) return;
            const auto target = *identityOf(name->target);
            const auto& node = syntaxOf(target);
            if (!std::holds_alternative<TraitDecl>(node) && !std::holds_alternative<AliasDecl>(node)) {
                fail(at, "type.trait", "An implementation must name a trait.");
                return;
            }
            auto identity = segment.arguments ? traitApplication(ref.file, target, *segment.arguments) : declarationType(target);
            if (pattern) identity = substitute(*pattern, identity, arguments);
            if (specialized) identity = specializeType(owner, identity);
            if (result.table[identity].form != TypeForm::Trait) {
                if (identity != error) fail(at, "type.trait", "An implementation needs one concrete trait.");
                return;
            }
            const auto trait = declarationOf(identity);
            const auto module = index.graph.files.at(ref.file).module;
            const auto& type = result.table[owner];
            if (
                !impl.inlineImplementation
                && module != index.graph.files.at(trait.file).module
                && (!type.declaration || module != index.graph.files.at(type.declaration->first).module)
            )
                fail(at, "type.trait-module", "An implementation belongs in the module of the trait or of the type.");
            if (!specialized) checker().checkImplementationInterface(segment, owner, identity);
            auto& entry = implementations[owner].emplace_back(ImplementedTrait{trait, identity, ref, at});
            const auto& members = traits.at(*result.table[identity].declaration);
            for (auto op : members.operators)
                if (operatorDecl(op).body) entry.defaults.push_back(op);
            NameIndex::TypeMembers definitions;
            NameIndex::addMembers(definitions, ast(ref.file), impl.body.members);
            entry.operators = std::move(definitions.operators);
            for (const auto& [symbol, member] : definitions.names)
                if (member.kind == "method") entry.methods.emplace(symbol, *identityOf(member));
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
            if (members && concreteType(owner) && indexedSpecializations.insert(owner).second) {
                if (!result.table[owner].parts.empty()) {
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
                                || std::ranges::any_of(arguments, [&](ID value) { return !concreteType(value); })) continue;
                            ArgumentFailure ignored;
                            const auto at = ast(impl.implementation.file).decls[impl.implementation.declaration.index].source;
                            if (!requirements(*impl.parameters, arguments, at, {}, {}, &ignored)) continue;
                            for (std::size_t i = 0; i < arguments.size(); ++i)
                                implementationArguments[owner].emplace(pattern.parameters[i], arguments[i]);
                            indexImplementation(impl.implementation, owner, true, &pattern, arguments);
                        }
                }
                if (members->enumeration && !members->blocks.empty()) {
                    const auto ref = members->blocks.front();
                    const auto& en = std::get<EnumDecl>(syntaxOf(ref));
                    if (en.trait) addForwarding(owner, ref.file, *en.trait, specializeType(owner, type(ref.file, *en.trait)));
                }
            }
            const auto it = implementations.find(owner);
            return it == implementations.end() ? nullptr : &it->second;
        }

        inline const ImplementedTrait* implementation(ID owner, ID trait) {
            if (const auto* entries = implementationsFor(owner))
                for (const auto& item : *entries)
                    if (item.identity == trait && (item.forwarded || implementationEnabled(item.implementation, owner))) return &item;
            return nullptr;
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
            const auto id = type(field.file, std::get<FieldRequirementDecl>(syntaxOf(field)).type);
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

        inline void validateDefaults() {
            for (const auto& [site, members] : traits) {
                const DeclarationRef ref{site.first, DeclID{site.second}};
                auto trait = declarationType(ref);
                if (trait == deferred) {
                    const auto pattern = traitParameters.find(site);
                    const auto& decl = std::get<TraitDecl>(syntaxOf(ref));
                    if (pattern == traitParameters.end() || !decl.name) continue;
                    // Member types can depend on unknown type arguments. Value
                    // parameters retain their declared type for default arguments.
                    auto arguments = pattern->second.parameters;
                    for (auto& arg : arguments) if (result.table[arg].form == TypeForm::Parameter) arg = deferred;
                    trait = result.table.intern({TypeForm::Trait, std::string(interner.text(decl.name->symbol)), std::move(arguments), {}, site});
                }
                const auto check = [&](DeclarationRef method) {
                    const auto at = ast(method.file).decls[method.declaration.index].source;
                    if (dependsOnParameter(at)) return;
                    FunctionInstance frame{at, method.declaration, {}, {}, {}};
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
            const auto* impl = implementation(*instance.owner, *instance.trait);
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
                bindOperator(expr.equalityOperator, expr.equalityInstance);
                bindOperator(expr.iterationOperator, expr.iterationInstance);
            }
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
            const auto* fn = std::get_if<FunctionDecl>(&syntaxOf(requirement));
            auto ref = requirement;
            if (fn) {
                if (!fn->name) return {};
                const auto found = impl.methods.find(fn->name->symbol);
                if (found != impl.methods.end()) ref = found->second;
                else if (!fn->body && !impl.forwarded) return {};
            }
            else if (!impl.forwarded) {
                const auto found = implementingOperator(requirement, owner, impl);
                if (found) ref = *found;
                else if (!operatorDecl(requirement).body) return {};
            }
            const auto& params = methodParameters(ref);
            if ((params ? params->items.size() : 0) != args.size()) return {};
            const auto sig = concreteSignature != deferred ? concreteSignature : traitSignature(ref, owner, impl.identity, args);
            if (sig.index <= inferred.index) return {};
            std::vector<ID> key{owner, impl.identity};
            key.insert(key.end(), args.begin(), args.end());
            auto id = checker().functionInstance(at, ref, key, sig, owner, parameterSlots);
            if (!id) return {};
            auto& instance = result.instances[*id];
            instance.trait = impl.identity;
            instance.defaultMethod = ref == requirement;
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
                        if (const auto* implementation = this->implementation(payload, impl.identity)) {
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

        inline bool matchingSignature(DeclarationRef requirement, DeclarationRef definition, ID owner, ID trait) {
            if (const auto* expected = std::get_if<FunctionDecl>(&syntaxOf(requirement))) {
                const auto& actual = std::get<FunctionDecl>(syntaxOf(definition));
                if (!std::ranges::equal(expected->parameters.items, actual.parameters.items, {}, &Parameter::pack, &Parameter::pack)) return false;
            }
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
                if (want != substitute(*actual, got, expected->parameters)) return false;
            }
            return traitSignature(requirement, owner, trait, expected->parameters) == traitSignature(definition, owner, trait, expected->parameters);
        }
    };
} // namespace AOO::Frontend