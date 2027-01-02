#pragma once

#include <ranges>

#include "ReflectionChecker.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct TypeExpressions : ReflectionChecker<TypeChecker> {
        using ReflectionChecker<TypeChecker>::ReflectionChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        inline std::optional<ID> reflectedTypeItem(FileID file, TypeOrExpr written, TypeOrExpr base, const PathSegment& segment) {
            const auto* name = operandName(file, written);
            if (name && name->target.status == NameStatus::Error) return error;
            if (name && name->target.kind == "reflection-namespace")
                return fail(name->range, "type.reflection-item", "Write an item after the reflection namespace.");
            const auto item = resolveReflection(file, base, segment);
            if (!item) return {};
            if (item->type == error) return error;
            if (item->kind != ReflectionKind::Type && item->kind != ReflectionKind::Trait)
                return fail(segment.name->at.source, "type.name-category", "This reflection item does not denote a type or trait.");
            if (item->type == deferred) {
                if (auto dependent = checker().dependentSyntax(file, written)) {
                    auto name = std::string(interner.text(segment.name->symbol));
                    if (item->dependentSubject) {
                        const auto [space, subject] = *item->dependentSubject;
                        dependent->reflectionSpace = space;
                        return checker().deferredType(std::move(*dependent), std::move(name), {subject});
                    }
                    return checker().deferredType(std::move(*dependent), std::move(name));
                }
            }
            return item->type;
        }

        inline ID elementType(ID subject, SourceRange at) {
            if (subject == error) return error;
            subject = result.table.valueType(subject);
            auto shape = &result.table[subject];
            if (shape->form == TypeForm::Nullable) shape = &result.table[shape->parts.front()];
            switch (shape->form) {
                case TypeForm::Array: case TypeForm::Slice: case TypeForm::Range: case TypeForm::InclusiveRange:
                    return shape->parts.front();
                case TypeForm::Pointer: {
                    const auto form = result.table[result.table.valueType(shape->parts.front())].form;
                    if (form != TypeForm::Trait) return shape->parts.front();
                    break;
                }
                default: break;
            }
            std::vector<DiagnosticRelated> related;
            if (dependentUse) related.push_back({*dependentUse, "Instantiated here"});
            return fail(at, "type.array-reflection", "`ElementType` requires an array, slice, pointer to a type, or range.", {}, std::move(related));
        }

        inline const std::optional<ComptimeParameterList>* typeDeclarationParameters(DeclarationRef ref) const {
            const auto& syntax = syntaxOf(ref);
            if (const auto* record = std::get_if<TypeDecl>(&syntax)) return &record->parameters;
            if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) return &enumeration->parameters;
            if (const auto* trait = std::get_if<TraitDecl>(&syntax)) return &trait->parameters;
            if (const auto* alias = std::get_if<AliasDecl>(&syntax)) return &alias->parameters;
            return nullptr;
        }

        inline std::optional<DeclarationRef> openTypeDeclaration(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                if (const auto* group = std::get_if<GroupType>(&ast(file).types[id->index].syntax))
                    return openTypeDeclaration(file, group->type);
            }
            else {
                const auto expr = ungroup(file, std::get<ExprID>(operand));
                if (const auto* wrapped = std::get_if<TypeOperandExpr>(&ast(file).exprs[expr.index].syntax))
                    return openTypeDeclaration(file, wrapped->type);
            }
            const auto* ref = identity(operandName(file, operand));
            if (!ref) return {};
            const auto* params = typeDeclarationParameters(*ref);
            if (!params || pathBaseArguments(file, operand)) return {};
            if (*params) return *ref;
            if (const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref)); alias && !alias->trait) {
                const auto target = declarationType(*ref);
                if (genericDeclaration(target)) return declarationOf(target);
            }
            return {};
        }

        inline std::optional<DeclarationRef> openPathAlias(FileID file, const PathExpr& path) {
            const auto ref = openTypeDeclaration(file, path.base);
            if (!ref) return {};
            if (const auto* alias = std::get_if<AliasDecl>(&syntaxOf(*ref)); alias && !alias->trait) return ref;
            return {};
        }

        inline GenericFunction openAliasPattern(DeclarationRef ref, const AliasDecl& alias, SourceRange at) {
            auto& definition = typeAlias(ref, *alias.parameters);
            if (!definition.parameters) return {error};
            auto pattern = *definition.parameters;
            pattern.signature = result.table.valueType(aliasTarget(ref, alias, definition, pattern.parameters, at));
            return pattern;
        }

        inline ID bareTypeDeclaration(FileID file, TypeOrExpr operand) {
            const NameUse* name = nullptr;
            if (const auto* type = std::get_if<TypeID>(&operand)) {
                const auto& syntax = ast(file).types[type->index].syntax;
                if (const auto* group = std::get_if<GroupType>(&syntax)) return bareTypeDeclaration(file, group->type);
                if (const auto* named = std::get_if<NamedType>(&syntax); named && !named->arguments) name = use(file, *type);
                if (const auto* path = std::get_if<PathType>(&syntax); path && !path->segment.arguments) name = use(file, *type);
            }
            else {
                const auto expr = ungroup(file, std::get<ExprID>(operand));
                const auto& syntax = ast(file).exprs[expr.index].syntax;
                if (const auto* wrapped = std::get_if<TypeOperandExpr>(&syntax)) return bareTypeDeclaration(file, wrapped->type);
                if (!typeArguments(file, expr)) name = use(file, expr);
            }
            if (const auto* ref = identity(name)) {
                const auto& syntax = syntaxOf(*ref);
                if (const auto* record = std::get_if<TypeDecl>(&syntax); record && record->parameters && record->name)
                    return nominal(*ref, *record->name);
                if (const auto* enumeration = std::get_if<EnumDecl>(&syntax); enumeration && enumeration->parameters && enumeration->name)
                    return nominal(*ref, *enumeration->name);
                if (const auto* alias = std::get_if<AliasDecl>(&syntax); alias && !alias->trait && alias->name) {
                    if (!alias->parameters) return declarationType(*ref);
                    const Site site{ref->file, ref->declaration.index};
                    if (cyclicTypeAliases.contains(site)) return error;
                    if (activeAlias(site)) return aliasCycle(site, name->range);
                    // This value denotes the declaration for comparison and
                    // forwarding. An application still produces its target.
                    return result.table.intern({TypeForm::AliasDeclaration, std::string(interner.text(alias->name->symbol)), {}, {}, site});
                }
            }
            return deferred;
        }

        inline ID aliasOperand(FileID file, TypeOrExpr operand) {
            const auto declaration = bareTypeDeclaration(file, operand);
            return declaration == deferred ? typeArgument(file, operand) : declaration;
        }

        inline bool valueBasedTypePath(FileID file, TypeOrExpr operand) const {
            const auto* written = std::get_if<TypeID>(&operand);
            if (!written) return true;
            const auto& syntax = ast(file).types[written->index].syntax;
            if (const auto* path = std::get_if<PathType>(&syntax)) return valueBasedTypePath(file, path->base);
            if (const auto* group = std::get_if<GroupType>(&syntax)) return valueBasedTypePath(file, group->type);
            return std::holds_alternative<TypeOf>(syntax);
        }

        inline ID namedValueType(FileID file, const NameUse* name, const ComptimeArgumentList* args = nullptr,
            std::optional<TypeOrExpr> base = {}, std::optional<TypeOrExpr> written = {}) {
            if (args && (!name || name->target.status != NameStatus::Deferred || !base))
                return appliedType(file, name, *args);
            if (!args) {
                if (const auto* ref = identity(name)) {
                    const auto& syntax = syntaxOf(*ref);
                    const auto* trait = std::get_if<TraitDecl>(&syntax);
                    const auto* alias = std::get_if<AliasDecl>(&syntax);
                    const auto* params = trait ? &trait->parameters : alias && alias->trait ? &alias->parameters : nullptr;
                    if (params && *params) {
                        if (std::ranges::all_of((*params)->items, [](const auto& param) { return param.pack || !param.defaults.empty(); })) {
                            const ComptimeArgumentList omitted{{name->range, {}}, {}, {}};
                            return appliedType(file, name, omitted);
                        }
                        return fail(name->range, "type.deduction-missing", "Use a concrete instantiation of this trait.");
                    }
                }
            }
            const auto type = resolved(name, true, deferred);
            if (!name || type == error) return type;
            const auto* identity = this->identity(name);
            if (identity) {
                // A bare forwarding alias inherits the original declaration's
                // defaults. A type path still has separate deduction rules.
                const auto ref = genericDeclaration(type) ? declarationOf(type) : *identity;
                const auto& syntax = syntaxOf(ref);
                const auto* record = std::get_if<TypeDecl>(&syntax);
                const auto* enumeration = std::get_if<EnumDecl>(&syntax);
                const auto* params = record && record->parameters ? &*record->parameters
                    : enumeration && enumeration->parameters ? &*enumeration->parameters : nullptr;
                if (params && std::ranges::all_of(params->items, [](const auto& param) { return param.pack || !param.defaults.empty(); })) {
                    const ComptimeArgumentList omitted{{name->range, {}}, {}, {}};
                    return appliedType(file, name, omitted);
                }
                if (genericDeclaration(type) || params)
                    return fail(name->range, "type.deduction-missing", "Use a concrete instantiation of this type.");
            }
            if (base && name->target.kind == "type-dependent") {
                const auto* root = operandName(file, *base);
                const auto* ref = this->identity(root);
                const auto known = ref && (std::holds_alternative<TypeDecl>(syntaxOf(*ref))
                    || std::holds_alternative<EnumDecl>(syntaxOf(*ref)) || std::holds_alternative<AliasDecl>(syntaxOf(*ref)));
                const bool valueBased = valueBasedTypePath(file, *base);
                if (valueBased || known || (root && (root->target.status == NameStatus::Builtin || root->target.kind == "comptime-parameter"))) {
                    const auto owner = valueBased ? reflectionType(file, *base) : typeArgument(file, *base);
                    if (owner == error) return error;
                    if (!needsTypeInformation(owner)) {
                        if (const auto* members = membersOf(owner)) {
                            if (auto found = members->names.find(*name->name); found != members->names.end()) {
                                if (!memberVisible(*members, *name->name, name->range))
                                    return fail(name->range, "type.private-field", "This member is private here.");
                                return fail(name->range, "type.name-category", "This member does not denote a type.");
                            }
                        }
                        return fail(name->range, "resolve.type-member", "The type has no type member named "
                            + diagnosticCode(interner.text(*name->name)) + ".");
                    }
                    if (owner.index > inferred.index && !concreteType(owner) && written)
                        if (auto expression = checker().dependentSyntax(file, *written))
                            return checker().deferredType(std::move(*expression), result.table.spelling(owner) + ":" + std::string(interner.text(*name->name)));
                }
            }
            return type;
        }

        inline ID typeArgument(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) return type(file, *id);
            const auto id = std::get<ExprID>(operand);
            const auto& node = ast(file).exprs[id.index];
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&node.syntax)) return type(file, wrapped->type);
            if (const auto* group = std::get_if<GroupExpr>(&node.syntax)) return typeArgument(file, group->expression);
            if (const auto* binary = std::get_if<BinaryExpr>(&node.syntax)) {
                const auto op = interner.text(binary->operation);
                if (op == "&" || op == "|") return combination(op, typeArgument(file, binary->left), typeArgument(file, binary->right));
            }
            if (const auto* folded = std::get_if<FoldExpr>(&node.syntax)) return checker().combinationFold(file, id, *folded);
            if (const auto* literal = std::get_if<LiteralExpr>(&node.syntax); literal && interner.text(literal->spelling) == "void") {
                result.files.at(file).typeLiterals.insert(id.index);
                return result.table.primitive("void");
            }
            if (const auto* path = std::get_if<PathExpr>(&node.syntax)) {
                if (auto item = reflectedTypeItem(file, id, path->base, path->segment)) return *item;
                if (auto handle = reflectionHandle(file, id); handle && handle->owner != error)
                    return fail(node.source, "type.name-category", "A reflection handle does not denote a type.");
                return namedValueType(file, use(file, id), typeArguments(file, id), path->base, id);
            }
            if (std::holds_alternative<NameExpr>(node.syntax)) return namedValueType(file, use(file, id), typeArguments(file, id));
            if (const auto* args = typeArguments(file, id)) return appliedType(file, use(file, id), *args);
            // The parser preserves ambiguous type/value syntax until the parameter category is known.
            if (const auto* postfix = std::get_if<PostfixExpr>(&node.syntax); postfix && interner.text(postfix->operation) == "!") {
                warnExplicitMutableVoid(file, postfix->operand, node.source);
                return result.table.wrap(TypeForm::Mutable, typeArgument(file, postfix->operand));
            }
            if (const auto* array = std::get_if<IndexExpr>(&node.syntax); array && !array->slice) {
                const auto* name = operandName(file, array->operand);
                const auto pack = packBinding(name);
                if (packParameters.contains(pack) || (result.table[pack].form == TypeForm::Pack
                    && (!result.table.knownPackLength(pack) || !listPackPatterns.empty())))
                    return packElementPattern(file, pack, array->index);
                if (result.table[pack].form == TypeForm::Pack) {
                    if (const auto index = packIndex(file, *array, pack)) return result.table[pack].parts[*index];
                    return error;
                }
                const auto element = typeArgument(file, array->operand);
                checker().checkVoidStorage(file, array->operand, element, "array element");
                return arrayType(file, element, array->index);
            }
            if (const auto* range = std::get_if<RangeExpr>(&node.syntax); range && range->first && range->last)
                return rangeType(node.source, typeArgument(file, *range->first), typeArgument(file, *range->last), range->inclusive);
            if (const auto* fn = std::get_if<CallExpr>(&node.syntax)) {
                SemanticType shape{TypeForm::Function, {}, {requireWrittenCallableType(file, fn->callee, typeArgument(file, fn->callee), true)}};
                if (shape.parts.front() == error) return error;
                const auto append = [&](const Argument& arg) -> ID {
                    if (!arg.value || arg.name || arg.useDefault)
                        return fail(arg.at.source, "type.argument-type", "A function type requires parameter types here.");
                    auto value = *arg.value;
                    const auto* prefix = std::get_if<PrefixExpr>(&ast(file).exprs[value.index].syntax);
                    const bool transfer = prefix && interner.text(prefix->operation) == "~";
                    const auto parameter = transfer ? prefix->operand : value;
                    const bool mut = callableMutableType(file, parameter);
                    if (transfer && mut)
                        return fail(arg.at.source, "type.callable-transfer-mutability", "A transfer parameter type cannot have a top-level !.");
                    shape.transfers.push_back(transfer);
                    const auto typed = requireWrittenCallableType(file, parameter, typeArgument(file, parameter), false);
                    checker().checkVoidStorage(file, parameter, typed, "parameter");
                    if (typed.index <= inferred.index) return typed;
                    shape.parts.push_back(bindingType(typed, mut));
                    return typed;
                };
                for (const auto& arg : fn->arguments.items) {
                    if (!arg.expansion) {
                        const auto value = append(arg);
                        if (value.index <= inferred.index) return value;
                        continue;
                    }
                    const auto first = result.diagnostics.size();
                    const auto frames = expand(arg.at.source);
                    if (!frames) return first == result.diagnostics.size() ? deferred : error;
                    for (const auto& frame : *frames) {
                        const auto value = inExpansion(frame, [&] { return append(arg); });
                        if (value.index <= inferred.index) return value;
                    }
                }
                return callableType(std::move(shape));
            }
            return fail(node.source, "type.argument-type", "This compile-time argument must be a type.");
        }

        inline ID type(FileID file, TypeID id) {
            if (invalidAutoTypes.contains({file, id.index})) {
                explainFailure();
                return error;
            }
            if (readingPackPattern || runtimePackPattern || !listPackPatterns.empty()) return readType(file, id);
            const auto at = ast(file).types[id.index].source;
            auto& lexical = scope(at);
            const auto resolve = [&](auto& cached, auto key) {
                if (const auto found = cached.find(key); found != cached.end()) return found->second;
                const auto firstDiagnostic = result.diagnostics.size();
                const auto resolvedType = readType(file, id);
                markDefinitionOperation(firstDiagnostic, at);
                cached.emplace(std::move(key), resolvedType);
                return resolvedType;
            };
            const auto value = activeExpansion(at) ? resolve(lexical.expandedSyntaxTypes, patternSite(file, id.index))
                : resolve(lexical.syntaxTypes, Site{file, id.index});
            if (recordMemoryLayouts && concreteType(value)) result.layoutTypes[at].insert(value);
            return value;
        }

        enum struct WrittenAuto { Absent, Complete, Operand };

        inline WrittenAuto writtenAuto(FileID file, TypeOrExpr operand) const {
            const auto* id = std::get_if<TypeID>(&operand);
            if (!id) return WrittenAuto::Absent;
            const auto& syntax = ast(file).types[id->index].syntax;
            const auto composed = [&](TypeOrExpr part) {
                return writtenAuto(file, part) == WrittenAuto::Absent ? WrittenAuto::Absent : WrittenAuto::Operand;
            };
            const auto composedPair = [&](TypeOrExpr first, TypeOrExpr last) {
                return composed(first) == WrittenAuto::Operand ? WrittenAuto::Operand : composed(last);
            };
            if (const auto* builtin = std::get_if<BuiltinType>(&syntax))
                return interner.text(builtin->spelling) == "auto" ? WrittenAuto::Complete : WrittenAuto::Absent;
            if (const auto* group = std::get_if<GroupType>(&syntax)) return writtenAuto(file, group->type);
            if (const auto* qual = std::get_if<QualifierType>(&syntax))
                return interner.text(qual->qualifier) == "!" ? writtenAuto(file, qual->type) : composed(qual->type);
            if (const auto* slice = std::get_if<SliceType>(&syntax)) return composed(slice->element);
            if (const auto* array = std::get_if<ArrayType>(&syntax)) return composed(array->element);
            if (const auto* range = std::get_if<RangeType>(&syntax)) return composedPair(range->first, range->last);
            if (const auto* iterator = std::get_if<IteratorType>(&syntax)) return composedPair(iterator->yielded, iterator->returned);
            if (const auto* path = std::get_if<PathType>(&syntax)) return composed(path->base);
            if (const auto* trait = std::get_if<TraitCombinationType>(&syntax)) return composedPair(trait->left, trait->right);
            if (const auto* fold = std::get_if<TraitFoldType>(&syntax)) return composed(fold->operand);
            return WrittenAuto::Absent;
        }

        std::set<Site> invalidAutoTypes;

        // These checks depend only on the written type, even in an uninstantiated body.
        inline void checkWrittenAuto(FileID file) {
            enum struct Context { Binding, Alias, Field };
            const auto check = [&](std::optional<TypeID> id, Context context = Context::Binding) {
                if (!id) return;
                const auto spelling = writtenAuto(file, *id);
                if (spelling == WrittenAuto::Absent || (context == Context::Binding && spelling == WrittenAuto::Complete)) return;
                const auto at = ast(file).types[id->index].source;
                if (!invalidAutoTypes.emplace(file, id->index).second) return;
                switch (context) {
                    case Context::Alias: fail(at, "type.auto-alias", "A type alias needs a complete type.", "Write the complete type."); break;
                    case Context::Field: fail(at, "type.unresolved-check", "The compiler could not determine the type of this binding."); break;
                    case Context::Binding: fail(at, "type.auto-operand", "Only `!` can follow `auto`.", "Write `auto` or the complete type."); break;
                }
            };
            for (const auto& node : ast(file).decls) {
                if (const auto* variables = std::get_if<VariableDecl>(&node.syntax)) check(variables->type);
                if (const auto* alias = std::get_if<AliasDecl>(&node.syntax); alias && !alias->trait) check(alias->target, Context::Alias);
                if (const auto* field = std::get_if<FieldDecl>(&node.syntax)) check(field->type, Context::Field);
                if (const auto* field = std::get_if<FieldRequirementDecl>(&node.syntax)) check(field->type, Context::Field);
            }
            for (const auto& node : ast(file).exprs) {
                if (const auto* cast = std::get_if<ConversionExpr>(&node.syntax)) check(cast->target);
                if (const auto* branch = std::get_if<IfExpr>(&node.syntax)) check(branch->head.type);
                if (const auto* lambda = std::get_if<LambdaExpr>(&node.syntax))
                    for (const auto& capture : lambda->captures.items) check(capture.type);
            }
            for (const auto& node : ast(file).stmts) {
                if (const auto* branch = std::get_if<IfStmt>(&node.syntax)) check(branch->head.type);
                if (const auto* loop = std::get_if<ForStmt>(&node.syntax); loop && loop->head) {
                    if (const auto* head = std::get_if<ConditionHead>(&*loop->head)) check(head->type);
                    if (const auto* head = std::get_if<IteratorFor>(&*loop->head)) check(head->type);
                }
            }
        }

        inline ID readType(FileID file, TypeID id) {
            const auto& node = ast(file).types[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorType>(syntax) || index.files.at(file)->hasError(node.source)) return error;
            if (const auto* builtin = std::get_if<BuiltinType>(&syntax)) {
                const auto name = interner.text(builtin->spelling);
                return name == "auto" ? inferred : result.table.primitive(name);
            }
            if (const auto* parameter = std::get_if<ImplementationParameterType>(&syntax)) {
                if (!parameter->parameter.name) return error;
                const auto at = parameter->parameter.name->at.source;
                const auto binding = global.bindings.find({at.file, at.begin});
                return binding == global.bindings.end() ? error : binding->second;
            }
            if (const auto* of = std::get_if<TypeOf>(&syntax)) {
                const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[of->expression.index].syntax);
                if (literal && interner.text(literal->spelling) == "self" && current && current->trait && current->owner && current->contains(node.source))
                    return current->defaultMethod ? checker().traitSelf(*current->trait) : *current->owner;
                const auto actual = checker().unevaluatedType(file, of->expression);
                if (actual == error) return error;
                if (auto dependent = checker().dependentSyntax(file, id)) return checker().deferredType(std::move(*dependent), "type(...)");
                return actual;
            }
            if (const auto* named = std::get_if<NamedType>(&syntax))
                return named->arguments ? appliedType(file, use(file, id), *named->arguments) : namedValueType(file, use(file, id));
            if (const auto* path = std::get_if<PathType>(&syntax)) {
                if (auto item = reflectedTypeItem(file, id, path->base, path->segment)) return *item;
                if (const auto handle = reflectionHandle(file, id))
                    return handle->owner == error ? error
                        : fail(node.source, "type.name-category", "A reflection handle does not denote a type.");
                return namedValueType(file, use(file, id), path->segment.arguments ? &*path->segment.arguments : nullptr, path->base, id);
            }
            if (const auto* group = std::get_if<GroupType>(&syntax)) return type(file, group->type);
            if (const auto* folded = std::get_if<TraitFoldType>(&syntax)) {
                const auto before = result.diagnostics.size();
                const auto frames = expand(node.source);
                if (!frames) return result.diagnostics.size() == before ? deferred : error;
                if (frames->empty()) return fail(current && current->callSite ? *current->callSite : node.source,
                    "type.pack-fold", "A fold requires at least one pack element.");
                ID combined = deferred;
                for (const auto& frame : *frames) {
                    const auto element = inExpansion(frame, [&] { return type(file, folded->operand); });
                    combined = combined == deferred ? element : combination(interner.text(folded->operation), combined, element);
                }
                return combined;
            }
            if (const auto* combined = std::get_if<TraitCombinationType>(&syntax))
                return combination(interner.text(combined->operation), type(file, combined->left), type(file, combined->right));
            if (const auto* qual = std::get_if<QualifierType>(&syntax)) {
                const auto op = interner.text(qual->qualifier);
                if (op != "!" && op != "?" && op != "*") return deferred;
                const auto operand = typeArgument(file, qual->type);
                const auto base = result.table.valueType(operand);
                if (op == "*" && result.table[base].form == TypeForm::TraitCombination && concreteType(base) && !result.table.traitPointee(base))
                    return fail(node.source, "type.trait-pointer", "A trait pointer must identify a concrete trait or an intersection of concrete traits.");
                if (result.table[operand].name == "^")
                    return rejectWrittenNoreturnConstruct(node.source);
                if (
                    op == "?"
                    && operand != error
                    && concreteType(operand)
                    && result.table[operand].form != TypeForm::Pointer
                    && (result.table[operand].form != TypeForm::Closure || !result.table[operand].captures.empty())
                )
                    return fail(node.source, "type.nullable-type", "Only a pointer or a closure without captures can be nullable.");
                return result.table.wrap(op == "!" ? TypeForm::Mutable : op == "?" ? TypeForm::Nullable : TypeForm::Pointer, operand);
            }
            if (const auto* range = std::get_if<RangeType>(&syntax)) {
                return rangeType(node.source, type(file, range->first), type(file, range->last), range->inclusive);
            }
            if (const auto* slice = std::get_if<SliceType>(&syntax)) {
                const auto element = typeArgument(file, slice->element);
                if (result.table[element].name == "^") return rejectWrittenNoreturnConstruct(node.source);
                return result.table.wrap(TypeForm::Slice, element);
            }
            if (const auto* array = std::get_if<ArrayType>(&syntax)) {
                if (const auto handle = reflectionHandle(file, id))
                    return handle->owner.index <= inferred.index ? handle->owner
                        : fail(node.source, "type.name-category", "A reflection handle does not denote a type.");
                if (array->length) {
                    const auto pack = packBinding(operandName(file, array->element));
                    if (packParameters.contains(pack) || (result.table[pack].form == TypeForm::Pack
                        && (!result.table.knownPackLength(pack) || !listPackPatterns.empty())))
                        return packElementPattern(file, pack, *array->length);
                    if (result.table[pack].form == TypeForm::Pack) {
                        if (const auto index = packIndex(file, IndexExpr{{}, *array->length, false}, pack)) return result.table[pack].parts[*index];
                        return error;
                    }
                }
                auto element = valueTypeAt(typeArgument(file, array->element), node.source);
                checker().checkVoidStorage(file, array->element, element, "array element");
                if (result.table[element].name == "^") return rejectWrittenNoreturnConstruct(node.source);
                if (array->lengthParameter) {
                    if (!array->lengthParameter->name || element == error) return error;
                    const auto at = array->lengthParameter->name->at.source;
                    const auto binding = global.bindings.find({at.file, at.begin});
                    if (binding == global.bindings.end()) return error;
                    SemanticType shape{TypeForm::Array, {}, {element}};
                    shape.lengthParameter = binding->second;
                    return result.table.intern(std::move(shape));
                }
                if (array->inferLength) return result.table.wrap(TypeForm::Array, element);
                return array->length ? arrayType(file, element, *array->length) : deferred;
            }
            if (const auto* iterator = std::get_if<IteratorType>(&syntax)) {
                const auto yielded = typeArgument(file, iterator->yielded);
                const auto returned = type(file, iterator->returned);
                if (yielded == error || returned == error) return error;
                if (yielded == deferred || returned == deferred) return deferred;
                return result.table.intern({TypeForm::Iterator, {}, {yielded, returned}});
            }
            const auto callableSignature = [&](TypeID output, const Parameters& parameters, TypeForm kind) {
                const auto sig = signature(file, output, parameters, kind, deferred, SignatureSource::WrittenType);
                if (sig == deferred && std::ranges::any_of(parameters.items, &Parameter::expansion)) {
                    if (auto expression = checker().dependentSyntax(file, id)) {
                        expression->callableForm = kind;
                        std::vector<ID> patterns{type(file, output)};
                        const auto& resolved = names.at(file);
                        for (const auto& param : parameters.items) {
                            if (!param.expansion) {
                                const auto written = param.type ? type(file, *param.type) : error;
                                if (written == error) return error;
                                patterns.push_back(bindingType(written, !param.transfer && callableMutableType(file, *param.type)));
                                continue;
                            }
                            auto& part = expression->callableExpansions.emplace_back(patterns.size(), std::vector<ID>{});
                            const auto selected = resolved.expansionUses.find(param.at.source.begin);
                            if (selected == resolved.expansionUses.end()) continue;
                            for (const auto used : selected->second) part.packs.push_back(packBinding(&resolved.uses[used], true));
                        }
                        return checker().deferredType(std::move(*expression), "expanded callable type", std::move(patterns));
                    }
                }
                return sig;
            };
            if (const auto* fn = std::get_if<FunctionType>(&syntax)) return callableSignature(fn->result, fn->parameters, TypeForm::Function);
            if (const auto* fn = std::get_if<ClosureType>(&syntax)) {
                const auto sig = callableSignature(fn->result, fn->parameters, TypeForm::Closure);
                if (sig.index <= inferred.index || fn->captures.empty() || result.table[sig].form == TypeForm::DependentType) return sig;
                auto shape = result.table[sig];
                for (auto c : fn->captures) {
                    const auto capture = valueTypeAt(type(file, c), ast(file).types[c.index].source);
                    if (capture.index <= inferred.index) return capture;
                    shape.captures.push_back(bindingType(capture, writtenMutableType(file, c)));
                }
                return result.table.intern(std::move(shape));
            }
            return deferred;
        }

        inline ID arrayLengthValue(FileID file, ExprID bound) {
            const auto type = constantExpression(file, bound, fixedType(deferred));
            if (type == error) return error;
            if (type == deferred || type == inferred) return record(file, bound).explainedError ? error : deferred;
            const auto at = ast(file).exprs[bound.index].source;
            if (result.table[type].name == "^" && nonconstantBranch(file, bound))
                return failConstant(file, bound, {"type.array-length", "An array length must be known at compile time.", at});
            if (!integerType(type) || !result.table[type].name.starts_with('u'))
                return fail(at, "type.array-length", "An array length must be an unsigned integer.");
            if (const auto bits = record(file, bound).constantBits) return result.table.valueArgument(type, *bits);
            if (checker().pendingConstant(file, bound)) return deferred;
            return failConstant(file, bound, {"type.array-length", "An array length must be known at compile time.", at});
        }

        inline ID evaluateDependent(const DependentExpression& bound, ID want = deferred) {
            using Kind = DependentExpression::Kind;
            const auto operand = bound.kind == Kind::Type ? TypeOrExpr{TypeID{bound.node}} : TypeOrExpr{ExprID{bound.node}};
            const auto at = operandRange(bound.file, operand);
            const auto key = std::pair{bound, want};
            if (const auto failed = dependentFailures.find(key); failed != dependentFailures.end()) {
                const auto& [range, code, use] = failed->second;
                if (std::ranges::any_of(result.diagnostics, [&](const Diagnostic& issue) {
                    return issue.range == range && issue.code == code && (!use || std::ranges::any_of(issue.related, [&](const auto& note) {
                        const auto* site = std::get_if<SourceRange>(&note.location);
                        return site && *site == *use;
                    }));
                })) {
                    if (specializingType && bound.kind == Kind::Type && code == "type.deduction-missing")
                        if (const auto missing = missingTypeApplications.find(range); missing != missingTypeApplications.end())
                            missing->second.owners.insert(*specializingType);
                    explainFailure();
                    return error;
                }
                dependentFailures.erase(failed);
            }
            auto [it, fresh] = evaluatedExpressions.try_emplace(key);
            if (!fresh) {
                if (it->second) {
                    const auto type = *it->second;
                    if (specializingType && bound.kind == Kind::Type && result.table[type].form == TypeForm::Nominal)
                        recordTypeApplicationParent(type, *specializingType);
                    return type;
                }
                if (bound.kind != Kind::Value || want != deferred)
                    return fail(at, "type.declaration-cycle", "This compile-time expression depends on itself.");
                return fail(at, "type.array-length", "This array length depends on itself.");
            }
            const auto evaluate = [&] {
                checkEvaluation(at);
                FunctionInstance evaluation{at, {}, {}, {}, {}};
                evaluation.owner = bound.owner;
                evaluation.trait = bound.trait;
                evaluation.defaultMethod = bound.defaultMethod;
                struct Restore {
                    TypeExpressions& checker;
                    FunctionInstance* caller;
                    Scope scope;
                    bool wrapping;
                    std::optional<SourceRange> operatorRange;
                    std::optional<SourceRange> typeSyntax;

                    ~Restore() {
                        checker.constantCallers.pop_back();
                        checker.current = caller;
                        checker.local = std::move(scope);
                        checker.wrapping = wrapping;
                        checker.operatorOperandRange = operatorRange;
                        checker.evaluatingTypeSyntax = typeSyntax;
                    }
                } restore{*this, std::exchange(current, &evaluation), std::exchange(local, {}),
                    std::exchange(wrapping, false), std::exchange(operatorOperandRange, {}),
                    std::exchange(evaluatingTypeSyntax, bound.kind == Kind::Type ? std::optional{at} : std::nullopt)};
                constantCallers.push_back({restore.caller, currentID, &restore.scope});
                local.bindings = bound.bindings;
                return inExpansion(ExpansionFrame{bound.expansion}, [&] {
                    if (bound.kind != Kind::Value) return typeArgument(bound.file, operand);
                    const auto expr = std::get<ExprID>(operand);
                    if (want == deferred) {
                        if (checker().runtimeInput(bound.file, expr))
                            return failConstant(bound.file, expr, {"type.array-length", "An array length must be known at compile time.", at});
                        return arrayLengthValue(bound.file, expr);
                    }
                    const auto actual = constantExpression(bound.file, expr, fixedType(want), true);
                    const auto value = actual == error ? error : knownValue(bound.file, expr, want);
                    return value == deferred
                        ? failConstant(bound.file, expr, {"type.comptime-value", "The argument must be known at compile time.", at}) : value;
                });
            };
            const auto firstDiagnostic = result.diagnostics.size();
            ID value;
            try {
                value = evaluate();
            } catch (...) {
                evaluatedExpressions.erase(it);
                throw;
            }
            if (dependentUse)
                for (auto& diagnostic : result.diagnostics | std::views::drop(firstDiagnostic))
                    if (diagnostic.range != *dependentUse && std::ranges::none_of(diagnostic.related, [&](const auto& note) {
                        const auto* range = std::get_if<SourceRange>(&note.location);
                        return range && *range == *dependentUse;
                    }))
                        diagnostic.related.push_back({*dependentUse, "Instantiated here"});
            // A failure can only be reused while the diagnostic that explains
            // it is still published. Trials discard their copy of this cache.
            if (value == error && !speculative && std::ranges::all_of(bound.bindings, [&](const auto& binding) { return concreteType(binding.second); })) {
                const auto emitted = result.diagnostics | std::views::drop(firstDiagnostic);
                const auto issue = std::ranges::find_if(emitted, [](const Diagnostic& issue) {
                    return issue.severity == DiagnosticSeverity::Error;
                });
                if (issue != emitted.end()) dependentFailures.emplace(key, DependentFailure{issue->range, issue->code, dependentUse});
            }
            if (value.index > inferred.index && concreteType(value)) it->second = value;
            else evaluatedExpressions.erase(it);
            return value;
        }

        inline ID arrayType(FileID file, ID element, ExprID bound, bool symbolic = false) {
            if (element == deferred || element == error) return element;
            const auto at = ast(file).exprs[bound.index].source;
            const auto* direct = use(file, ungroup(file, bound));
            auto parameter = valueBinding(direct);
            if (symbolic && direct && direct->target.binding) {
                const auto where = *direct->target.binding;
                if (const auto found = global.bindings.find({where.file, where.begin}); found != global.bindings.end())
                    parameter = found->second;
            }
            if (
                result.table[parameter].form == TypeForm::ValueParameter
                && std::holds_alternative<NameExpr>(ast(file).exprs[ungroup(file, bound).index].syntax)
            ) {
                const auto t = result.table[parameter].parts.front();
                SemanticType array{TypeForm::Array, {}, {element}};
                // In <type U, U N>, N can deduce a length before U is known.
                // Recheck the original bound after substitution, just like N + 1.
                if (result.table[t].form == TypeForm::Parameter)
                    array.dependentExpression = DependentExpression{file, bound.index, {{{direct->target.binding->file, direct->target.binding->begin}, parameter}}};
                else if (!integerType(t) || !result.table[t].name.starts_with('u'))
                    return fail(at, "type.array-length", "An array length must be an unsigned integer.");
                array.lengthParameter = parameter;
                return result.table.intern(std::move(array));
            }
            if (auto expression = checker().dependentExpression(file, bound, symbolic)) {
                SemanticType array{TypeForm::Array, {}, {element}};
                array.dependentExpression = std::move(expression);
                return result.table.intern(std::move(array));
            }
            if (symbolic) return deferred;
            const auto value = arrayLengthValue(file, bound);
            if (value.index <= inferred.index) return value;
            return result.table.wrap(TypeForm::Array, element, result.table[value].bits);
        }

        inline ID rangeType(SourceRange at, ID first, ID last, bool inclusive) {
            if (first == error || last == error) return error;
            if (first == deferred || last == deferred) return deferred;
            if (first != last || (!integerType(first) && result.table[first].form != TypeForm::Parameter))
                return fail(at, "type.range-bounds", "Both range bounds must have the same integer type.");
            return result.table.wrap(inclusive ? TypeForm::InclusiveRange : TypeForm::Range, first);
        }

        // A dependent path can start with either a type expression or a
        // value. Its base supplies a static type only, never a bound receiver.
        inline ID pathOwner(FileID file, ExprID id, const PathExpr& path) {
            auto& owner = record(file, id).pathOwner;
            if (owner) return *owner;
            const auto* base = std::get_if<ExprID>(&path.base);
            if (checker().writtenTraitCombination(file, path.base)) owner = checker().traitOperand(file, path.base);
            else if (base && !checker().namesType(file, *base)) {
                const auto previous = std::exchange(pathBase, ast(file).exprs[base->index].source);
                const auto& syntax = ast(file).exprs[ungroup(file, *base).index].syntax;
                const auto use = std::holds_alternative<TraitQueryExpr>(syntax) ? ExpressionUse::Projection : ExpressionUse::Value;
                owner = result.table.withoutOuterAttributes(checker().expression(file, *base, fixedType(deferred), false, use));
                pathBase = previous;
            }
            else {
                const auto* args = pathBaseArguments(file, path.base);
                if (const auto* trait = pathTraitDeclaration(file, path)) {
                    owner = args ? checker().traitApplication(file, *trait, *args, true)
                        : resolved(operandName(file, path.base), true, deferred);
                } else {
                    const auto declaration = bareTypeDeclaration(file, path.base);
                    if (result.table[declaration].form == TypeForm::AliasDeclaration) {
                        const auto alias = declarationOf(declaration);
                        owner = openAliasPattern(alias, std::get<AliasDecl>(syntaxOf(alias)), operandRange(file, path.base)).signature;
                    } else owner = declaration == deferred ? typeArgument(file, path.base) : declaration;
                }
            }
            return *owner;
        }

        inline ID dependentMember(FileID file, ExprID id, const PathExpr& path) {
            const auto& name = *path.segment.name;
            const auto at = name.at.source;
            const auto owner = pathOwner(file, id, path);
            auto& checked = record(file, id);
            if (isTraitPath(file, path, owner)) {
                const auto trait = pathTrait(file, path, owner, at);
                if (trait.index <= inferred.index) return trait;
                if (checker().traitMember(checked, name, deferred, trait, false) == error) return error;
                return uncalledTraitPath(at);
            }
            if (owner == error || owner == deferred) return owner;
            const auto& shape = result.table[owner];
            if (shape.form == TypeForm::TraitImplementation) {
                if (shape.parts.empty()) return queryMemberError(at);
                return checker().traitMember(checked, name, shape.parts[0], shape.parts[1], false);
            }
            if (shape.form == TypeForm::Pointer)
                return fail(at, "type.pointer-member", "Reach the member through the pointee type.");
            if (const auto* members = membersOf(owner)) {
                const auto found = members->names.find(name.symbol);
                if (found != members->names.end()) {
                    if (found->second.kind != "method") {
                        if (found->second.kind == "field") return fieldPathError(at, path.segment);
                        return deferred;
                    }
                    if (!memberVisible(*members, name.symbol, at)) return fail(at, "type.private-field", "This member is private here.");
                    const auto ref = *identityOf(found->second);
                    checked.target = ref;
                    const auto& fn = std::get<FunctionDecl>(syntaxOf(ref));
                    if (fn.comptimeParameters || runtimePacks(fn.parameters) || genericDeclaration(owner) || openPathAlias(file, path)) return deferred;
                    if (path.segment.arguments) return fail(at, "type.argument-count", "This function has no compile-time parameters.");
                    if (shape.parts.empty()) return declarationType(ref);
                    return instantiateMethod(file, id, at, ref, fn, owner);
                }
                if (!members->completeBody) { explainFailure(); return deferred; }
            }
            if (shape.form != TypeForm::TraitSelf && !concreteType(owner)) {
                if (!checkingDefinitions || !membersOf(owner)) return deferred;
            }
            const auto first = result.diagnostics.size();
            fail(at, "resolve.type-member", "The type has no member named " + diagnosticCode(interner.text(name.symbol)) + ".");
            markDefinitionOperation(first, at);
            return error;
        }

        inline bool matchesPathOwner(FileID file, const PathExpr& path, ID owner, ID actual, SourceRange at) {
            if (owner == error || result.table[owner].declaration != result.table[actual].declaration) return false;
            if (const auto alias = openPathAlias(file, path))
                return checker().openRequirementMatches({.type = owner, .open = *alias}, actual, at);
            return owner == actual || genericDeclaration(owner);
        }

        inline std::optional<ID> variant(FileID file, ExprID id, Expected context, const Arguments* args = nullptr, bool requireArguments = true) {
            const auto expected = context.type;
            const auto original = id;
            id = ungroup(file, id);
            const auto* entry = use(file, id);
            const auto at = entry ? entry->range : ast(file).exprs[id.index].source;
            const auto access = selectedVariantSyntax(file, original) ? reflectionHandle(file, id) : std::nullopt;
            if (current && access && access->kind == HandleKind::Variant && access->owner != error)
                local.expressionPatterns[patternSite(file, id.index)] = access->variantPattern;
            if (access && access->owner.index <= inferred.index) return access->owner;
            if (access && access->kind != HandleKind::Variant) return reflectionValueError(at);
            if (!access && (!entry || !entry->name)) return {};
            std::optional<DeclarationRef> selection;
            const DeclarationRef* ref = nullptr;
            if (access) {
                selection = handleMember(*access);
                ref = &*selection;
            }
            else if (entry->target.kind == "variant") ref = identity(entry);
            else if (
                const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax);
                path
                && path->segment.name
                && entry->target.kind == "type-dependent"
            ) {
                const auto owner = pathOwner(file, id, *path);
                const auto* members = membersOf(owner);
                if (!members || !members->enumeration) return {};
                const auto found = members->names.find(*entry->name);
                if (found != members->names.end() && found->second.kind == "variant") ref = identityOf(found->second);
                else if (!members->completeBody) {
                    if (expected != owner && hasCompoundHole(owner)) return unknownHoleOperation();
                    return owner;
                }
            }
            else if (std::holds_alternative<NameExpr>(ast(file).exprs[id.index].syntax) && result.table[expected].declaration) {
                const auto& pattern = result.table[context.pattern];
                if (pattern.form != TypeForm::Nominal || pattern.declaration != result.table[expected].declaration) return {};
                const auto it = index.members.find(*pattern.declaration);
                if (it == index.members.end()) return {};
                const auto member = it->second.names.find(*entry->name);
                if (member == it->second.names.end() || member->second.kind != "variant") {
                    if (it->second.enumeration && !it->second.completeBody && entry->target.status == NameStatus::None) return expected;
                    return {};
                }
                if (entry->target.status == NameStatus::Error) return error;
                if (entry->target.status != NameStatus::None)
                    return fail(entry->range, "type.ambiguous-variant", "Use the full variant path to distinguish it from the visible binding.");
                ref = std::get_if<DeclarationRef>(&*member->second.identity);
            }
            if (!ref) return {};
            record(file, id).target = *ref;
            if (access) {
                record(file, original).target = *ref;
                if (!args) record(file, original).builtin = "reflected-variant";
            }
            const auto& enumeration = std::get<EnumDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
            auto owner = access ? access->owner : declarationType({ref->file, ref->declaration});
            auto pattern = current && access ? access->variantPattern : deferred;
            if (enumeration.parameters && !access) {
                const Site key{ref->file, ref->declaration.index};
                if (!typeParameters.contains(key)) return deferred;
                const auto& nominalParameters = typeParameters.at(key);
                auto params = nominalParameters;
                const auto* declared = &*enumeration.parameters;
                ID aliasTemplate = deferred;
                owner = deferred;
                if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax)) {
                    const auto explicitType = pathOwner(file, id, *path);
                    if (const auto alias = openPathAlias(file, *path)) {
                        const auto& declaration = std::get<AliasDecl>(syntaxOf(*alias));
                        params = openAliasPattern(*alias, declaration, at);
                        aliasTemplate = params.signature;
                        declared = &*declaration.parameters;
                    }
                    else if (!genericDeclaration(explicitType)) owner = explicitType;
                } else if (std::holds_alternative<NameExpr>(ast(file).exprs[id.index].syntax)
                    && result.table[expected].declaration == key && !genericDeclaration(expected)) {
                    owner = expected;
                    pattern = context.pattern;
                }
                if (owner == error || aliasTemplate == error) return error;
                if (owner == deferred) {
                    const auto& variant = variantItem(*ref);
                    std::vector<ID> values(params.parameters.size(), deferred);
                    std::vector<ID> patterns(values.size(), deferred);
                    const auto hasContext = result.table[expected].declaration == key && concreteType(expected);
                    if (variant.payload && args && args->items.size() == 1 && args->items.front().value) {
                        const auto arg = *args->items.front().value;
                        const auto kind = argumentKind(file, arg);
                        if (kind == ArgumentKind::Typed || kind == ArgumentKind::GenericCall || (kind == ArgumentKind::Quoted && !hasContext)) {
                            const auto actual = kind == ArgumentKind::GenericCall ?
                                checker().nestedCallType(file, arg, DeductionMode::Independent) :
                                checker().expression(file, arg, fixedType(deferred), false, ExpressionUse::Consuming);
                            if (actual == error) return error;
                            auto payload = type(ref->file, *variant.payload);
                            if (aliasTemplate != deferred) payload = substitute(nominalParameters, payload, result.table[aliasTemplate].parts);
                            const std::vector<bool> locked(values.size());
                            if (params.match(result.table, payload, actual, values, locked) != GenericFunction::Match::Success)
                                return fail(ast(file).exprs[arg.index].source, "type.mismatch", "The payload does not match this variant.");
                            if (current) params.match(result.table, payload, expressionPattern(file, arg), patterns, locked);
                        }
                    }
                    if (hasContext && aliasTemplate != deferred) {
                        auto contextual = values;
                        const std::vector<bool> locked(values.size());
                        if (params.match(result.table, aliasTemplate, expected, contextual, locked) == GenericFunction::Match::Success
                            && substitute(params, aliasTemplate, contextual) == expected) {
                            values = std::move(contextual);
                            if (current) params.match(result.table, aliasTemplate, context.pattern, patterns, locked);
                        }
                    }
                    for (std::size_t i = 0; i < values.size(); ++i) {
                        if (values[i] != deferred) continue;
                        if (hasContext && aliasTemplate == deferred) {
                            values[i] = result.table[expected].parts[i];
                            const auto& source = result.table[context.pattern];
                            patterns[i] = source.declaration == key && i < source.parts.size() ? source.parts[i] : inferred;
                            continue;
                        }
                        if (context.operandProbe) {
                            operandNeedsContext = true;
                            return deferred;
                        }
                        if (!requireArguments) return deferred;
                        const auto& param = declared->items[i];
                        if (param.defaults.empty() && !param.pack) return fail(at, "type.deduction-missing", "Supply a compile-time argument for " + diagnosticCode(interner.text(param.name->symbol)) + ".");
                        values[i] = defaultArgument(*declared, params, values, i);
                        if (values[i].index <= inferred.index) return values[i];
                    }
                    auto shape = result.table[nominal(*ref, *enumeration.name)];
                    if (aliasTemplate == deferred) {
                        shape.parts = values;
                        owner = internType(shape, at);
                    } else {
                        if (!checker().requirements(*declared, values, at)) return error;
                        owner = substitute(params, aliasTemplate, values);
                    }
                    if (current && owner.index > inferred.index) {
                        for (std::size_t i = 0; i < patterns.size(); ++i)
                            if (patterns[i] == deferred) patterns[i] = values[i];
                        if (aliasTemplate == deferred) {
                            shape.parts = std::move(patterns);
                            pattern = result.table.intern(std::move(shape));
                        } else pattern = substitute(params, aliasTemplate, patterns);
                    }
                    if (owner.index <= inferred.index) return owner;
                    instantiationSites.try_emplace(owner, ast(file).exprs[id.index].source);
                    if (!permittedType(owner, at)) return error;
                }
                if (!membersOf(owner) || result.table[owner].declaration != Site{ref->file, ref->declaration.index}) return deferred;
            }
            const auto& item = std::get<Variant>(enumeration.body.variants[ref->declarator]);
            if (pattern == deferred && !(current && access)) {
                pattern = owner == expected ? context.pattern : owner;
                if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax))
                    pattern = writtenPattern(file, path->base, owner);
            }
            if (current && pattern != owner) local.expressionPatterns[patternSite(file, id.index)] = pattern;
            SemanticType value{TypeForm::ValueArgument, {}, {owner}};
            value.variant = {ref->file, ref->declaration.index, ref->declarator};
            if (item.payload && (args || result.table[specializeType(owner, type(ref->file, *item.payload))].name != "void")) {
                if (!args || args->items.size() != 1 || !args->items[0].value || args->items[0].name || args->items[0].useDefault)
                    return fail(at, "type.variant-payload", "Supply one positional payload for this variant.");
                const auto declared = type(ref->file, *item.payload);
                const auto payload = specializeType(owner, declared);
                const auto expr = *args->items[0].value;
                if (checker().expression(file, expr, {payload, specializeType(pattern, declared)}, false, ExpressionUse::Consuming) == error) return error;
                const auto known = knownValue(file, expr, payload);
                if (known == deferred) return owner;
                value.elements.append(known);
            }
            else if (args) return fail(at, "type.variant-payload", "Write a payload-free variant without parentheses.");
            else if (item.payload) {
                const auto unit = result.table.primitive("void");
                value.elements.append(result.table.intern({TypeForm::ValueArgument, {}, {unit}}));
            }
            const auto* members = membersOf(owner);
            if (members && (members->destructors.empty() || storedGlobalValues.contains({file, id.index}))) {
                const auto known = result.table.intern(std::move(value));
                record(file, id).constantValue = known;
                if (access) record(file, original).constantValue = known;
            }
            return owner;
        }

        inline ID rangeType(FileID file, const RangeExpr& range, ID bound) {
            const auto form = range.inclusive ? TypeForm::InclusiveRange : TypeForm::Range;
            auto constants = literals(file);
            if (bound == deferred && range.first && range.last && constants.matches(*range.first) && constants.matches(*range.last))
                return result.table.wrap(form, constants.commonBounds(*range.first, *range.last));
            const bool inferFirst = bound == deferred && range.first && constants.matches(*range.first) && range.last;
            ID first = deferred, last = deferred;
            if (range.first && !inferFirst) first = checker().expression(file, *range.first, fixedType(bound));
            if (range.last) last = checker().expression(file, *range.last, fixedType(bound == deferred && integerType(first) && constants.matches(*range.last) ? first : bound));
            if (inferFirst) first = checker().expression(file, *range.first, fixedType(result.table[last].name == "^" ? deferred : last));
            if (first == error || last == error) return error;
            const auto leaves = [&](ID type) { return result.table[type].name == "^"; };
            const bool diverges = leaves(first) || leaves(last);
            if (!diverges && ((range.first && first == deferred) || (range.last && last == deferred))) return deferred;
            for (auto item : {range.first, range.last}) {
                const auto type = item ? record(file, *item).type : deferred;
                if (type != deferred && !leaves(type) && !integerType(type))
                    return fail(ast(file).exprs[item->index].source, "type.range-bounds", "A range bound must have an integer type.");
            }
            if (diverges) return result.table.primitive("^");
            if (bound != deferred) return result.table.wrap(form, bound);
            if (!range.first) return result.table.wrap(form, last);
            if (!range.last) return result.table.wrap(form, first);
            if (result.table.accepts(first, last, false)) {
                finish(file, *range.last, last, first, false);
                return result.table.wrap(form, first);
            }
            if (result.table.accepts(last, first, false)) {
                finish(file, *range.first, first, last, false);
                return result.table.wrap(form, last);
            }
            return fail(ast(file).exprs[range.last->index].source, "type.range-bounds", "The range bounds have no common integer type.");
        }
    };
} // namespace AOO::Frontend