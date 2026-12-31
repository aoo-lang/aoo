#pragma once

#include "OperatorChecker.hpp"
#include "TargetLayouts.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct MemberChecker : OperatorChecker<TypeChecker> {
        using OperatorChecker<TypeChecker>::OperatorChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        // An index used as a receiver is typed before we know whether the
        // member needs self!. Propagate the final access through fields and
        // nested indices without checking the index expressions again.
        inline bool projectionAccess(FileID file, ExprID id, bool mut) {
            for (;;) {
                id = ungroup(file, id);
                const auto& node = ast(file).exprs[id.index];
                if (const auto* member = std::get_if<MemberExpr>(&node.syntax)) {
                    if (member->dereference) return true;
                    id = member->operand;
                    continue;
                }
                if (std::holds_alternative<TraitQueryExpr>(node.syntax)) {
                    const auto receiver = record(file, id).traitReceiver;
                    if (!receiver) return true;
                    id = *receiver;
                    continue;
                }
                const auto* index = indexExpression(file, id);
                if (!index) return true;
                auto& checked = record(file, id);
                const auto owner = record(file, index->operand).type;
                const auto form = result.table[owner].form;
                if (form == TypeForm::Pointer || form == TypeForm::Slice) mut = false;
                if (checked.target && checked.type.index > inferred.index) {
                    const auto& params = operatorDecl(*checked.target).parameters.items;
                    if (params.empty()) return false;
                    const bool selected = params.front().mutableReceiver;
                    if (checked.rangeType != deferred) mut = selected;
                    else if (mut != selected) {
                        auto match = lookupOperator(node.source, owner, mut ? "[]!" : "[]", 2, 0);
                        if (match.failed) return false;
                        if (!match.ref) {
                            if (match.ambiguous) fail(node.source, "type.ambiguous-operator", "More than one visible trait supplies this indexing operator.");
                            else fail(node.source, "type.index", "This value has no matching index operator.");
                            return false;
                        }
                        const auto sig = indexOperatorSignature(file, id, match, owner, index->index, record(file, index->index).type);
                        if (sig.index <= inferred.index) return false;
                        checked.target = match.ref;
                        checked.instance = match.instance;
                    }
                    checked.provisionalIndex = false;
                }
                id = index->operand;
            }
        }

        inline bool mutableStorage(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index];
            if (category(file, id) == ValueCategory::Prvalue) return true;
            if (const auto* fold = std::get_if<FoldExpr>(&node.syntax); fold && record(file, id).foldPatterns.size() == 1) {
                if (const auto* operand = std::get_if<ExprID>(&fold->operand)) {
                    const ExpansionFrame frame{record(file, id).foldPatterns.front()};
                    return inExpansion(frame, [&] { return mutableStorage(file, *operand); });
                }
            }
            if (const auto* member = std::get_if<MemberExpr>(&node.syntax)) {
                if (!member->dereference) return mutableStorage(file, member->operand);
                const auto& pointer = result.table[record(file, member->operand).type];
                return pointer.form == TypeForm::Pointer && result.table[pointer.parts.front()].form == TypeForm::Mutable;
            }
            if (const auto* index = indexExpression(file, id)) {
                if (record(file, id).builtin == "field-element") return mutableStorage(file, index->operand);
                if (const auto selected = record(file, id).packElement) {
                    const auto pack = packBinding(operandName(file, index->operand), true);
                    return result.table[pack].form == TypeForm::Pack && result.table[result.table[pack].parts[*selected]].form == TypeForm::Mutable;
                }
                const auto& container = result.table[record(file, index->operand).type];
                if (container.form == TypeForm::Array) return mutableStorage(file, index->operand);
                if (container.form == TypeForm::Slice || container.form == TypeForm::Pointer) return result.table[container.parts.front()].form == TypeForm::Mutable;
                if (auto target = record(file, id).target) {
                    const auto& params = operatorDecl(*target).parameters.items;
                    return !params.empty() && params.front().mutableReceiver;
                }
            }
            if (const auto* name = use(file, id)) {
                if (selectedPackElement(*name)) return result.table[packBinding(name)].form == TypeForm::Mutable;
                if (const auto* ref = identity(name)) return result.table[declarationType(*ref)].form == TypeForm::Mutable;
                if (name->target.binding) {
                    const auto at = *name->target.binding;
                    auto& bindings = scope(at).bindings;
                    auto it = bindings.find({at.file, at.begin});
                    return it != bindings.end() && result.table[it->second].form == TypeForm::Mutable;
                }
            }
            return false;
        }

        inline ID enumTag(const NameIndex::TypeMembers& members) {
            for (auto ref : members.blocks) {
                const auto& decl = std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                if (decl.tagType) return type(ref.file, *decl.tagType);
            }
            return inferred;
        }

        inline ID memberType(FileID file, ExprID id, ID owner, const MemberExpr& member) {
            if (owner == error || result.table[owner].name == "^") return owner;
            if (owner == deferred) return deferred;
            auto selector = member.member.name;
            std::optional<ID> fieldOwner;
            std::optional<std::size_t> reflectedElement;
            if (member.handle) {
                const auto at = ast(file).exprs[member.handle->index].source;
                if (const auto handle = reflectionHandle(file, *member.handle)) {
                    if (const auto name = rangeFieldName(*handle); !name.empty()) {
                        auto receiver = owner;
                        if (member.dereference) {
                            if (result.table[owner].form != TypeForm::Pointer)
                                return fail(at, "type.member-pointer", "The `->` operator requires a non-nullable pointer.");
                            receiver = result.table.valueType(result.table[owner].parts.front());
                        }
                        if (receiver != handle->owner) return fail(at, "type.field-handle", "This handle does not denote a field of the receiver's type.");
                        record(file, id).builtin = name;
                        return result.table[receiver].parts.front();
                    }
                }
                const auto field = reflectedField(file, *member.handle);
                if (!field) return fail(at, "type.field-handle", "Member access requires a field handle.");
                fieldOwner = field->second;
                reflectedElement = field->first.fieldElement;
                if (fieldOwner->index <= inferred.index) return *fieldOwner;
                const auto& declared = fieldBinding(field->first).name;
                if (!declared) return fail(at, "type.field-handle", "This field handle has no declaration.");
                selector = SpelledName{{at, {}}, declared->symbol};
            }
            if (!selector) return deferred;
            const auto& name = *selector;
            auto& checked = record(file, id);
            checked.dispatchSlot.reset();
            checked.dispatchComponent.reset();
            if (member.dereference) {
                if (result.table[owner].form != TypeForm::Pointer) return fail(name.at.source, "type.member-pointer", "The `->` operator requires a non-nullable pointer.");
                owner = result.table.valueType(result.table[owner].parts.front());
            }
            if (fieldOwner && concreteType(owner) && result.table.valueType(*fieldOwner) != result.table.valueType(owner))
                return fail(name.at.source, "type.field-handle", "This handle does not denote a field of the receiver's type.");
            const auto& shape = result.table[owner];
            if (floatingType(owner) && interner.text(name.symbol) == "toBits") {
                checked.receiver = "self";
                checked.builtin = "toBits";
                return callableType({TypeForm::Closure, {}, {floatBitsType(owner)}});
            }
            if (shape.form == TypeForm::TraitImplementation) {
                if (shape.parts.empty()) return queryMemberError(name.at.source);
                checked.traitReceiver = record(file, ungroup(file, member.operand)).traitReceiver;
                if (!checked.traitReceiver) return fail(name.at.source, "type.trait-receiver", "A method or field needs an instance.");
                return traitMember(checked, name, shape.parts[0], shape.parts[1], true);
            }
            if (result.table.traitPointee(owner)) {
                auto trait = owner;
                if (shape.form == TypeForm::TraitCombination) {
                    for (std::size_t i = 0; i < shape.parts.size(); ++i) {
                        const auto part = shape.parts[i];
                        if (!traits.at(*result.table[part].declaration).names.contains(name.symbol)) continue;
                        if (checked.dispatchComponent) return fail(name.at.source, "type.ambiguous-method", "Several traits of this intersection declare this member.");
                        trait = part;
                        checked.dispatchComponent = i;
                    }
                    if (!checked.dispatchComponent) return fail(name.at.source, "type.unknown-member", "No trait in this intersection declares this member.");
                }
                return traitMember(checked, name, trait, trait, true, member.dereference);
            }
            if (shape.form == TypeForm::TraitSelf) return traitMember(checked, name, owner, shape.parts.front(), true);
            if (shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange) {
                const auto word = interner.text(name.symbol);
                if (word == "start" || word == "end") {
                    checked.builtin = word;
                    return shape.parts.front();
                }
            }
            if (shape.form == TypeForm::Slice) {
                auto word = interner.text(name.symbol);
                ID value = deferred;
                if (word == "len") value = result.table.primitive("usize");
                else if (word == "ptr") value = result.table.wrap(TypeForm::Pointer, shape.parts.front());
                if (value != deferred) {
                    checked.receiver = "self";
                    checked.builtin = word;
                    return callableType({TypeForm::Closure, {}, {value}});
                }
            }
            const auto* members = membersOf(owner);
            if (!members) return fallbackMethod(checked, name, owner);
            const auto it = members->names.find(name.symbol);
            if (it == members->names.end()) {
                if (!members->completeBody) explainFailure();
                return fallbackMethod(checked, name, owner);
            }
            const auto* ref = identityOf(it->second);
            if (!ref) return deferred;
            checked.target = *ref;
            if (it->second.kind == "variant") {
                if (enumTag(*members) != result.table.primitive("void")) return fail(name.at.source, "type.payload-access", "Only an untagged enum exposes its payload as a member.");
                if (!checkObjectSize(owner, ast(file).exprs[id.index].source)) return error;
                const auto& decl = std::get<EnumDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                const auto& item = std::get<Variant>(decl.body.variants[ref->declarator]);
                return item.payload ? specializeType(owner, type(ref->file, *item.payload), item.at.source) : error;
            }
            if (!memberVisible(*members, name.symbol, name.at.source)) return fail(name.at.source, "type.private-field", "This member is private here.");
            if ((it->second.kind == "field" || it->second.kind == "field-pack") && !checkObjectSize(owner, ast(file).exprs[id.index].source)) return error;
            if (it->second.kind == "field-pack") {
                const auto pack = fieldPackType(owner, name.symbol);
                const auto* entry = use(file, id);
                const auto element = reflectedElement ? reflectedElement : entry ? selectedPackElement(*entry) : std::nullopt;
                if (!element) return pack;
                const auto& types = result.table[pack];
                if (types.form != TypeForm::Pack || *element >= types.parts.size()) return deferred;
                checked.target->fieldElement = element;
                return types.parts[*element];
            }
            if (it->second.kind == "method") {
                const auto& fn = std::get<FunctionDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                    return fail(name.at.source, "type.static-receiver", "Call a static member through its type path.");
                const auto& self = fn.parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            if (it->second.kind == "method" && !shape.parts.empty()) {
                const auto& fn = std::get<FunctionDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                if (fn.comptimeParameters || runtimePacks(fn.parameters) || (!checkingDefinitions && !concreteType(owner))) return deferred;
                return instantiateMethod(file, id, ast(file).exprs[id.index].source, *ref, fn, owner);
            }
            if (it->second.kind == "field") return concreteField(owner, *ref, fieldBinding(*ref).at.source);
            return specializeType(owner, declarationType(*ref));
        }

        inline ID checkDefault(FileID file, ExprID id, Expected context) {
            const auto expected = context.type;
            const auto at = ast(file).exprs[id.index].source;
            const Site site{file, at.begin};
            const auto first = result.diagnostics.size();
            const bool contextual = !concreteType(expected);
            const auto want = contextual ? deferred : expected;
            DefaultEvaluation evaluation{at};
            auto* outer = std::exchange(evaluatingDefault, &evaluation);
            const auto actual = constantExpression(file, id, {want, context.pattern});
            evaluatingDefault = outer;

            const auto inside = [&](const Diagnostic& d) {
                return d.severity == DiagnosticSeverity::Error && file == d.range.file && at.begin <= d.range.begin && d.range.end <= at.end;
            };
            auto begin = result.diagnostics.begin() + first;
            // A generic target may be needed to type the initializer (e.g. T x = {}).
            // Its concrete instance will supply the missing context.
            if (evaluation.pendingCondition || (contextual && (actual == error || (actual == deferred && !checker().runtimeInput(file, id))))) {
                result.diagnostics.erase(std::remove_if(begin, result.diagnostics.end(), inside), result.diagnostics.end());
                return deferred;
            }
            if (actual == error || std::any_of(begin, result.diagnostics.end(), inside)) {
                if (compilerErrorIn(result.diagnostics, at)) explainFailure();
                defaultDiagnostics.erase(site);
                if (!defaultErrors.insert(site).second)
                    result.diagnostics.erase(std::remove_if(begin, result.diagnostics.end(), inside), result.diagnostics.end());
                return error;
            }

            const auto value = knownValue(file, id, want);
            if (value == deferred && checker().pendingConstant(file, id)) return deferred;
            if (value != deferred) return value;
            if (hasValueLayoutHole(actual) || hasValueLayoutHole(expected)) return deferred;
            if (std::ranges::any_of(names.at(file).diagnostics, inside)) return error;
            return rejectDefault(file, id, at, evaluation.address);
        }

        inline std::optional<DependentExpression> captureDependent(FileID file, TypeOrExpr syntax, DependentExpression::Kind kind,
            bool symbolic = false) {
            const auto at = operandRange(file, syntax);
            DependentExpression expression{file, std::visit([](auto node) { return node.index; }, syntax), {}, kind};
            const auto typed = kind != DependentExpression::Kind::Value;
            const auto& index = typed ? typedUses : parameterUses;
            const auto found = index.find(file);
            if (found == index.end()) return {};
            const auto& uses = found->second;
            bool dependent = false;
            auto first = std::ranges::lower_bound(uses, at.begin, {}, [](const NameUse* name) { return name->range.begin; });
            for (; first != uses.end() && (*first)->range.begin < at.end; ++first) {
                const auto& name = **first;
                if (name.range.end > at.end || (constantSlot && name.declarator && constantSlot != name.declarator)) continue;
                const auto where = *name.target.binding;
                if ((where.file != file && !typed) || (where.file == file && at.begin <= where.begin && where.begin < at.end)) continue;
                const auto& bindings = symbolic ? global.bindings : lexicalBindings(name);
                const Site site{where.file, where.begin};
                const auto param = bindings.find(site);
                if (param == bindings.end()) continue;
                const auto argument = symbolic ? param->second : specializeBinding(param->second, name.range);
                if (argument.index <= inferred.index) continue;
                expression.bindings.emplace(site, argument);
                dependent |= !concreteType(argument);
                if (runtimePackPattern && name.expansion == runtimePackPattern && !selectedPackElement(name)) {
                    const auto selection = packBinding(&name);
                    if (result.table[selection].runtimePackSource
                        && std::ranges::find(expression.runtimeSelections, selection) == expression.runtimeSelections.end()) {
                        expression.runtimeBoundary = runtimePackPattern;
                        expression.runtimeSelections.push_back(selection);
                        dependent = true;
                    }
                }
            }
            if (!dependent) return {};
            if (expression.runtimeBoundary) expression.expansion = expansionContext().path;
            if (typed && current && current->contains(at)) {
                expression.owner = current->owner;
                expression.trait = current->trait;
                expression.defaultMethod = current->defaultMethod;
                expression.expansion = expansionContext().path;
            }
            return expression;
        }

        inline std::optional<DependentExpression> dependentExpression(FileID file, ExprID expr, bool symbolic = false) {
            return captureDependent(file, expr, DependentExpression::Kind::Value, symbolic);
        }

        inline std::optional<DependentExpression> dependentSyntax(FileID file, TypeOrExpr syntax) {
            const auto kind = std::holds_alternative<TypeID>(syntax) ? DependentExpression::Kind::Type : DependentExpression::Kind::TypePath;
            return captureDependent(file, syntax, kind);
        }

        inline ID deferredType(DependentExpression expression, std::string spelling, std::vector<ID> patterns = {}) {
            SemanticType shape{TypeForm::DependentType, std::move(spelling), std::move(patterns)};
            shape.dependentExpression = std::move(expression);
            return result.table.intern(std::move(shape));
        }

        // A dependent default normally waits for substitution. An unconditional
        // runtime input can already be evaluated without a concrete target type.
        inline void checkGenericDefault(FileID file, ExprID expr, ID expected) {
            if (expected == error) return;
            if (dependsOnParameter(ast(file).exprs[expr.index].source) && !checker().runtimeInput(file, expr)) return;
            checkDefault(file, expr, fixedType(expected));
        }

        inline void checkGenericSignature(FileID file, const FunctionDecl& function) {
            const auto& tree = ast(file);
            if (const auto hole = callableTypeHole(tree, function.result, interner, true)) rejectCallableType(*hole);
            for (const auto& param : function.parameters.items) {
                if (!param.type) continue;
                if (const auto hole = callableTypeHole(tree, *param.type, interner, false)) {
                    rejectCallableType(*hole);
                    continue;
                }
                if (param.defaults.empty()) continue;
                const auto expected = runtimeParameterType(file, param);
                if (param.pack && !concreteType(expected)) continue;
                for (auto expr : param.defaults) checkGenericDefault(file, expr, expected);
            }
        }

        inline ID zeroFieldValue(ID type) {
            const auto& shape = result.table[type];
            if (shape.form != TypeForm::Array && shape.form != TypeForm::Nominal)
                return result.table.valueArgument(type, 0);
            SemanticType value{TypeForm::ValueArgument, {}, {type}};
            if (shape.form == TypeForm::Array) {
                if (*shape.length) value.elements.append(zeroFieldValue(shape.parts.front()), *shape.length);
            } else if (const auto* members = membersOf(type)) {
                if (members->enumeration) return result.table.valueArgument(type, 0);
                for (auto field : members->fields) value.elements.append(zeroFieldValue(concreteField(type, field)));
            }
            return result.table.intern(std::move(value));
        }

        inline ID fieldDefault(DeclarationRef ref, ID owner, ID element, std::optional<SourceRange> use = {}) {
            const auto& field = fieldBinding(ref);
            if (!concreteType(element)) return deferred;
            if (result.table[element].name == "void") return result.table.valueArgument(element, 0);
            if (ref.fieldElement) return deferred;
            if (!field.initializer)
                return index.cImports.translatedFiles.contains(ref.file) ? zeroFieldValue(element) : deferred;
            const auto expr = *field.initializer;
            const auto at = ast(ref.file).exprs[expr.index].source;
            const bool dependent = dependsOnParameter(at) || !concreteType(declarationType(ref));
            if (dependent && !concreteType(owner)) return deferred;
            const auto key = std::tuple{dependent ? owner : deferred, ref.file, expr.index};
            if (const auto cached = result.fieldDefaultValues.find(key); cached != result.fieldDefaultValues.end()) {
                if (cached->second == error) explainFailure();
                return cached->second;
            }
            if (!evaluatingFieldDefaults.insert(key).second)
                return fail(use.value_or(at), "type.declaration-cycle", "This field depends on its own default.");

            checkEvaluation(at);
            // Keep specialized expression records for lowering, including any lambda bodies.
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({current, currentID, &callerScope});
            current = nullptr;
            if (dependent) {
                currentID = result.instances.size();
                result.fieldDefaultInstances.insert_or_assign(key, currentID);
                current = &result.instances.emplace_back(FunctionInstance{at, ref.declaration, result.table[owner].parts, element, {}});
                current->owner = owner;
            }
            const auto savedWrapping = std::exchange(wrapping, false);
            const auto savedShortCircuit = std::exchange(shortCircuited, false);
            const auto value = checkDefault(ref.file, expr, {element, declarationType(ref)});
            shortCircuited = savedShortCircuit;
            wrapping = savedWrapping;
            current = constantCallers.back().instance;
            currentID = constantCallers.back().id;
            constantCallers.pop_back();
            local = std::move(callerScope);
            evaluatingFieldDefaults.erase(key);
            if (value != deferred) result.fieldDefaultValues.emplace(key, value);
            return value;
        }

        inline std::optional<LayoutMembers> layoutMembers(ID id) {
            const auto* members = membersOf(id);
            if (!members || !members->completeBody) return {};
            LayoutMembers shape;
            if (members->enumeration) {
                if (!result.enums.contains(id)) for (auto ref : members->blocks)
                    checker().checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
                const auto found = result.enums.find(id);
                if (found == result.enums.end()) return {};
                shape.tag = found->second.tag;
                for (const auto& [site, payload] : found->second.payloadTypes) shape.elements.push_back(payload);
            }
            else for (auto field : members->fields)
                shape.elements.push_back(concreteField(id, field, fieldBinding(field).at.source));
            return shape;
        }

        inline bool namesType(FileID file, ExprID expr) {
            const auto& syntax = ast(file).exprs[expr.index].syntax;
            if (std::holds_alternative<TypeOperandExpr>(syntax)) return true;
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) return namesType(file, group->expression);
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                const auto op = interner.text(binary->operation);
                return (op == "&" || op == "|") && (namesType(file, binary->left) || namesType(file, binary->right));
            }
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax); postfix && interner.text(postfix->operation) == "!")
                return namesType(file, postfix->operand);
            if (const auto* call = std::get_if<CallExpr>(&syntax)) {
                const auto callee = ungroup(file, call->callee);
                const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[callee.index].syntax);
                return (literal && interner.text(literal->spelling) == "void") || namesType(file, callee);
            }
            if (const auto* index = std::get_if<IndexExpr>(&syntax); index && !index->slice) return namesType(file, index->operand);
            const auto* target = use(file, expr);
            if (target && target->name) {
                bool reflection = target->target.kind == "reflection";
                if (const auto* path = std::get_if<PathExpr>(&syntax)) {
                    reflection |= indexedReflection(file, path->base);
                    const auto* base = operandName(file, path->base);
                    if (base && base->target.binding && !base->target.identity) {
                        const auto binding = *base->target.binding;
                        reflection |= loopHandles.contains({binding.file, binding.begin});
                    }
                    if (base && base->target.kind == "reflection-pack" && base->expansion) reflection = true;
                }
                if (reflection) {
                    const auto kind = reflectionItemKind(interner.text(*target->name));
                    return kind == ReflectionKind::Type || kind == ReflectionKind::Trait;
                }
            }
            return target
                && (
                    target->target.kind == "TypeDecl"
                    || target->target.kind == "EnumDecl"
                    || target->target.kind == "AliasDecl"
                    || target->target.kind == "alias"
                    || target->target.kind == "CKeywordType"
                    || target->target.kind == "TraitDecl"
                    || (target->target.kind == "comptime-parameter" && valueBinding(target) == deferred)
                    || namesTypePack(*target)
                    || (target->target.status == NameStatus::Builtin && target->name && detail::isPrimitiveTypeName(interner.text(*target->name)))
                );
        }

        inline ID valueFold(FileID file, ExprID id, const FoldExpr& fold, Expected expected, ExpressionUse context) {
            const auto at = ast(file).exprs[id.index].source;
            const auto before = result.diagnostics.size();
            const auto frames = expand(at);
            if (!frames) return result.diagnostics.size() == before ? deferred : error;
            const auto* operand = std::get_if<ExprID>(&fold.operand);
            if (!operand)
                return fail(at, "type.fold-kind", "A value fold requires a value pattern.");
            const auto op = interner.text(fold.operation);
            if (frames->empty()) {
                if (op == "&&" || op == "||") {
                    auto& checked = record(file, id);
                    checked.foldPatterns.clear();
                    checked.constantBits = op == "&&";
                    return result.table.primitive("bool");
                }
                const auto site = current && current->callSite ? *current->callSite : at;
                return fail(site, "type.pack-fold", "Only a fold with `&&` or `||` can be empty.", {},
                    site == at ? std::vector<DiagnosticRelated>{} : std::vector<DiagnosticRelated>{{at, "Empty fold pattern"}});
            }
            auto& paths = record(file, id).foldPatterns;
            paths.clear();
            for (const auto& frame : *frames) paths.push_back(frame.path);
            TypedExpression last;
            ID combined = deferred;
            if (frames->size() == 1) {
                combined = inExpansion(frames->front(), [&] {
                    const auto value = checker().expression(file, *operand, expected, false, context);
                    last = record(file, *operand);
                    record(file, *operand).conversions.clear();
                    return value;
                });
            } else {
                for (std::size_t i = 1; i < frames->size(); ++i) {
                    combined = inExpansion((*frames)[i], [&] {
                        auto& step = record(file, id);
                        step = {};
                        const auto left = i == 1 ? *operand : id;
                        const auto value = checker().binaryType(file, id, left, *operand, op,
                            i == 1 ? std::nullopt : std::optional{combined}, &(*frames)[i - 1]);
                        step.type = value;
                        last = step;
                        return value;
                    });
                    if (combined == error || combined == deferred) return combined;
                }
            }
            auto& checked = record(file, id);
            checked.constantBits = last.constantBits;
            checked.constantValue = last.constantValue;
            checked.unevaluatedConstant = last.unevaluatedConstant;
            return combined;
        }

        inline ID combinationFold(FileID file, ExprID id, const FoldExpr& fold) {
            const auto at = ast(file).exprs[id.index].source;
            const auto before = result.diagnostics.size();
            const auto frames = expand(at);
            if (!frames) return result.diagnostics.size() == before ? deferred : error;
            if (frames->empty())
                return fail(at, "type.pack-fold", "A fold requires at least one pack element.");
            const auto op = interner.text(fold.operation);
            if (op != "|" && op != "&") return fail(at, "type.fold-kind", "A trait fold uses `|` or `&`.");
            ID combined = deferred;
            bool first = true;
            for (const auto& frame : *frames) {
                const auto element = inExpansion(frame, [&] { return typeArgument(file, fold.operand); });
                if (element == error || element == deferred) return element;
                combined = first ? element : combination(op, combined, element);
                first = false;
            }
            return combined;
        }

        inline std::optional<std::size_t> functionInstance(SourceRange site, DeclarationRef ref, const std::vector<ID>& args, ID signature, std::optional<ID> owner,
            const std::vector<std::size_t>& parameterSlots = {}) {
            if ((owner && !permittedComponents(*owner, site)) || !permittedComponents(signature, site)) return {};
            const auto& declaration = syntaxOf(ref);
            if (const auto* fn = std::get_if<FunctionDecl>(&declaration)) {
                if (!permits(ref, fn->condition, fn->name, fn->comptimeParameters, args, owner, site)) return {};
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&declaration); op && op->condition) {
                if (!permits(ref, op->condition, {}, op->comptimeParameters, args, owner, site)) return {};
            }
            auto instanceArguments = args;
            if (const auto* fn = std::get_if<FunctionDecl>(&declaration); fn && runtimePacks(fn->parameters)) {
                const auto& shape = result.table[signature];
                std::vector<std::vector<ID>> groups(fn->parameters.items.size());
                for (std::size_t i = 0; i < parameterSlots.size(); ++i)
                    groups[parameterSlots[i]].push_back(shape.parts[i + 1]);
                for (std::size_t i = 0; i < groups.size(); ++i)
                    if (fn->parameters.items[i].pack) instanceArguments.push_back(result.table.pack(std::move(groups[i])));
            }
            const auto key = std::make_pair(Site{ref.file, ref.declaration.index}, std::move(instanceArguments));
            auto found = instanceIDs.find(key);
            std::optional<std::size_t> parent;
            if (current && currentID < result.instances.size() && current == &result.instances[currentID] && current->contains(site)) parent = currentID;
            if (found == instanceIDs.end()) {
                std::size_t recursiveDepth = 1;
                for (auto ancestor = parent; ancestor; ancestor = result.instances[*ancestor].parent) {
                    const auto& caller = result.instances[*ancestor];
                    if (caller.source.file != ref.file || caller.declaration != ref.declaration) continue;
                    recursiveDepth += caller.recursiveDepth;
                    if (recursiveDepth > maxInstantiationDepth) {
                        fail(depthDiagnostic(site));
                        return {};
                    }
                    break;
                }
                countInstance(site);
                found = instanceIDs.emplace(key, result.instances.size()).first;
                result.instances.push_back({ast(ref.file).decls[ref.declaration.index].source, ref.declaration, args, signature, parent});
                result.instances.back().recursiveDepth = recursiveDepth;
                result.instances.back().parameterSlots = parameterSlots;
                result.instances.back().owner = owner;
                instanceUses.emplace(found->second, site);
            }
            if (!checkingDefinitions && !speculative && !validatingDefault())
                instantiationEdges.push_back({parent, found->second, site});
            return found->second;
        }

        inline bool validateMemberAlias(ID owner, FileID file, TypeID id) {
            const auto at = ast(file).types[id.index].source;
            if (result.table[owner].parts.empty() || !concreteType(owner) || !usesTypeAlias(at)) return true;
            FunctionInstance evaluation{at, {}, {}, {}, {}};
            evaluation.owner = owner;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            const auto use = instantiationSites.find(owner);
            const auto enclosingAliasUse = std::exchange(memberAliasUse, use != instantiationSites.end() ? use->second : memberAliasUse.value_or(at));
            const auto value = type(file, id);
            memberAliasUse = enclosingAliasUse;
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            return value != error;
        }
    };
} // namespace AOO::Frontend