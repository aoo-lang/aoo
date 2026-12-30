#pragma once

#include "DeclarationResolution.hpp"
#include "TargetLayouts.hpp"
#include "reflection.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct ReflectionChecker : DeclarationResolution<TypeChecker> {
        using DeclarationResolution<TypeChecker>::DeclarationResolution;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        struct CheckedLayout {
            std::optional<Layout> value{};
            bool oversized = false;
        };

        inline CheckedLayout checkedLayout(ID id, SourceRange at) {
            TargetLayouts layouts(result.table, [&](ID part) { return checker().layoutMembers(part); },
                [&](ID ancestor, ID child) { return growingLayout(ancestor, child); });
            try {
                return {layouts.get(id)};
            } catch (const TargetLayouts::SizeLimit& issue) {
                if (std::ranges::none_of(result.diagnostics, [&](const Diagnostic& diagnostic) {
                    return diagnostic.code == "type.layout-size" && diagnostic.range == at;
                })) fail(at, "type.layout-size", issue.what());
                else explainFailure();
                return {.oversized = true};
            } catch (const std::runtime_error&) {
                // Incomplete and recursive types have their own diagnostics.
                return {};
            }
        }

        inline bool checkObjectSize(ID id, SourceRange at) {
            if (!concreteType(id)) return true;
            const auto form = result.table[result.table.valueType(id)].form;
            return (form != TypeForm::Array && form != TypeForm::Nominal && form != TypeForm::Closure) || !checkedLayout(id, at).oversized;
        }

        struct Handle {
            HandleKind kind;
            ID owner;
            std::size_t index = 0;
            std::optional<SourceRange> binding{};
            std::optional<SourceRange> origin{};
            ID variantPattern = deferred;
        };

        struct HandlePack {
            HandleKind kind;
            ID owner;
            std::size_t length = 0;
            ID variantPattern = deferred;

            inline Handle operator[](std::size_t index) const { return {kind, owner, index, {}, {}, variantPattern}; }
        };

        struct Reflection {
            ReflectionKind kind;
            ID type;
            std::optional<HandlePack> pack{};
            std::optional<ID> value{};
            std::optional<ID> layoutType{};
            std::optional<std::string> text{};
            bool unevaluated = false;
            std::optional<std::pair<ReflectionSpace, ID>> dependentSubject{};
        };

        std::map<Site, Handle> loopHandles;

        inline std::optional<ID> reflectionValueSubject(FileID file, TypeID id) {
            const auto& syntax = ast(file).types[id.index].syntax;
            if (const auto* group = std::get_if<GroupType>(&syntax)) {
                if (const auto handle = reflectionHandle(file, group->type); handle && handle->kind == HandleKind::Variant) {
                    if (handle->owner.index <= inferred.index) return handle->owner;
                    const auto payload = variantHandlePayload(*handle, ast(file).types[id.index].source);
                    if (payload.index <= inferred.index) return payload;
                    if (result.table[payload].name != "void")
                        return fail(ast(file).types[id.index].source, "type.variant-payload", "Supply one positional payload expression.");
                    return handle->owner;
                }
                return reflectionValueSubject(file, group->type);
            }
            if (const auto* path = std::get_if<PathType>(&syntax)) {
                if (const auto item = resolveReflection(file, path->base, path->segment);
                    item && (item->kind == ReflectionKind::Value || item->kind == ReflectionKind::Function)) return item->type;
            } else if (!std::holds_alternative<NamedType>(syntax)) return {};
            const auto* name = use(file, id);
            if (!name) return {};
            std::optional<DeclarationRef> declaration;
            if (const auto* ref = identity(name)) declaration = *ref;
            const auto* path = std::get_if<PathType>(&syntax);
            ID owner = deferred;
            if (path && path->segment.name && (name->target.kind == "method" || name->target.kind == "type-dependent")) {
                owner = reflectionType(file, path->base);
                if (owner == error) return error;
                if (const auto* members = membersOf(owner)) {
                    const auto found = members->names.find(path->segment.name->symbol);
                    if (found != members->names.end() && found->second.kind == "method") {
                        if (!memberVisible(*members, path->segment.name->symbol, name->range))
                            return fail(name->range, "type.private-field", "This member is private here.");
                        if (const auto* ref = identityOf(found->second)) declaration = *ref;
                    }
                }
            }
            if (declaration) {
                const auto ref = *declaration;
                const auto& declared = syntaxOf(ref);
                if (std::holds_alternative<VariableDecl>(declared)) return resolved(name, false, deferred);
                if (const auto* fn = std::get_if<FunctionDecl>(&declared)) {
                    const Site site{ref.file, ref.declaration.index};
                    const auto generic = generics.find(site);
                    if (const auto enclosing = owners.find(site); enclosing != owners.end() && owner != deferred
                        && (generic != generics.end() || typeParameters.contains(enclosing->second)))
                        return checker().genericMember(file, id, nullptr, fixedType(deferred), ref, *fn, enclosing->second, owner, DeductionMode::Final);
                    if (generic != generics.end()) return checker().genericValue(file, id, ref, *fn, checker().comptimeParameters(*fn),
                        generic->second, deferred);
                    return declarationType(ref);
                }
            }
            if (name->target.status == NameStatus::Local && !name->target.identity && name->target.binding) {
                const auto kind = name->target.kind;
                if ((kind == "comptime-parameter" && valueBinding(name) != deferred)
                    || (kind == "pack" && !namesTypePack(*name))
                    || (kind != "comptime-parameter" && kind != "pack"))
                    return resolved(name, false, deferred);
            }
            return {};
        }

        inline ID reflectionSubject(FileID file, TypeOrExpr base) {
            if (const auto* expr = std::get_if<ExprID>(&base); expr && !checker().namesType(file, *expr)
                && !checker().writtenTraitCombination(file, base)) {
                const auto& node = ast(file).exprs[ungroup(file, *expr).index];
                if (const auto* range = std::get_if<RangeExpr>(&node.syntax); range && range->first && range->last
                    && checker().namesType(file, *range->first) && checker().namesType(file, *range->last))
                    return checker().rangeType(node.source, checker().typeArgument(file, *range->first),
                        checker().typeArgument(file, *range->last), range->inclusive);
                const auto previous = std::exchange(pathBase, operandRange(file, base));
                const auto subject = checker().unevaluatedType(file, *expr);
                pathBase = previous;
                return result.table.valueType(checker().runtimeType(subject));
            }
            if (const auto* written = std::get_if<TypeID>(&base))
                if (const auto value = reflectionValueSubject(file, *written))
                    return result.table.valueType(checker().runtimeType(*value));
            return checker().runtimeType(checker().traitOperand(file, base));
        }

        inline ID reflectionType(FileID file, TypeOrExpr base) {
            return result.table.valueType(reflectionSubject(file, base));
        }

        inline bool reflectedTrait(ID id) const {
            const auto form = result.table[id].form;
            return form == TypeForm::Trait || form == TypeForm::TraitCombination || traitKindParameters.contains(id);
        }

        inline ID reflectionValueError(SourceRange at) {
            return fail(at, "type.handle-value", "A reflection handle cannot be used as a value.",
                "Use a field handle through a receiver or enclose a variant handle in parentheses.");
        }

        inline Reflection reflectionBits(ID type, std::uint64_t bits) {
            return {ReflectionKind::Value, type, {}, result.table.valueArgument(type, bits)};
        }

        inline Reflection reflectionBool(bool bits) {
            return reflectionBits(result.table.primitive("bool"), bits);
        }

        inline Reflection reflectionCount(std::uint64_t bits) {
            return reflectionBits(result.table.primitive("usize"), bits);
        }

        inline Reflection reflectionText(std::string_view bytes) {
            const auto byte = result.table.primitive("u8");
            const auto array = result.table.wrap(TypeForm::Array, byte, bytes.size());
            SemanticType value{TypeForm::ValueArgument, {}, {array}};
            for (unsigned char c : bytes) value.elements.append(result.table.valueArgument(byte, c));
            return {ReflectionKind::Value, array, {}, result.table.intern(std::move(value)), {}, std::string(bytes)};
        }

        inline std::string reflectionModule(const SemanticType& shape) const {
            if (!shape.declaration) return {};
            const auto file = shape.declaration->first;
            if (index.cImports.translatedFiles.contains(file)) return "\"C\"";
            std::string path;
            auto module = index.graph.files.at(file).module;
            while (index.graph.modules[module.index].parent) {
                const auto& step = index.graph.modules[module.index];
                path = std::string(interner.text(*step.name)) + (path.empty() ? "" : ":" + path);
                module = *step.parent;
            }
            return path;
        }

        inline std::size_t reflectionArgumentCount(ID owner) const {
            std::size_t count = 0;
            for (const auto arg : result.table[owner].parts) {
                const auto& type = result.table[arg];
                count += type.form == TypeForm::Pack ? type.parts.size() : 1;
            }
            return count;
        }

        inline std::pair<ID, std::size_t> reflectionArgument(const Handle& handle) const {
            auto offset = handle.index;
            std::size_t parameter = 0;
            for (const auto arg : result.table[handle.owner].parts) {
                const auto& type = result.table[arg];
                if (type.form == TypeForm::Pack) {
                    if (offset < type.parts.size()) return {type.parts[offset], parameter};
                    offset -= type.parts.size();
                } else if (offset-- == 0) return {arg, parameter};
                ++parameter;
            }
            return {error, parameter};
        }

        inline std::string_view rangeFieldName(Handle handle) const {
            const auto form = result.table[handle.owner].form;
            if (handle.kind != HandleKind::Field || (form != TypeForm::Range && form != TypeForm::InclusiveRange)) return {};
            return handle.index == 0 ? "start" : "end";
        }

        inline ID ensureEnumTag(ID owner) {
            const auto* members = membersOf(owner);
            if (!members || !members->enumeration) return error;
            if (!result.enums.contains(owner)) for (const auto ref : members->blocks)
                checker().checkEnum(ref, std::get<EnumDecl>(syntaxOf(ref)), owner);
            const auto found = result.enums.find(owner);
            return found == result.enums.end() ? deferred : found->second.tag;
        }

        inline std::optional<std::uint64_t> reflectedDiscriminant(ID owner, ConstantTarget variant) {
            const auto found = result.enums.find(owner);
            if (found == result.enums.end()) return {};
            for (const auto& [member, bits] : found->second.discriminants)
                if (variant == ConstantTarget{member.file, member.declaration.index, member.declarator}) return bits;
            return {};
        }

        inline ID reflectedEnumTag(ID owner, SourceRange at) {
            if (!concreteType(owner)) return owner == error ? error : deferred;
            const auto tag = ensureEnumTag(owner);
            if (tag == error) return fail(at, "type.enum-reflection", "`tag_of` requires a tagged enum.");
            if (result.table[tag].name == "void") return fail(at, "type.enum-reflection", "This enum has no tag.");
            return tag;
        }

        inline bool reflectionNeedsDestroy(ID subject) {
            std::set<ID> active;
            return result.table.needsDestruction(subject, [&](ID owner, const auto& child) {
                const auto* members = membersOf(owner);
                if (!members || !active.insert(owner).second) return false;
                bool needed = !members->destructors.empty();
                if (!needed && members->enumeration) {
                    needed = std::ranges::any_of(members->variants, [&](DeclarationRef ref) {
                        const auto& item = variantItem(ref);
                        return item.payload && child(checker().specializeType(owner, checker().type(ref.file, *item.payload)));
                    });
                } else if (!needed) {
                    needed = std::ranges::any_of(members->fields, [&](DeclarationRef ref) { return child(checker().concreteField(owner, ref)); });
                }
                active.erase(owner);
                return needed;
            });
        }

        inline void recordReflection(SourceRange at, ReflectionFact fact) {
            if (speculative) return;
            auto& facts = result.reflections[at.file][at];
            if (std::ranges::find(facts, fact) == facts.end()) facts.push_back(std::move(fact));
        }

        inline Reflection namespaceItem(FileID file, TypeOrExpr base, const PathSegment& segment, ReflectionSpace space,
                                        const NameUse* qualifier = nullptr) {
            ID subject = deferred;
            auto resolved = readNamespaceItem(file, base, segment, space, subject, qualifier);
            if (resolved.type == deferred && subject.index > inferred.index)
                resolved.dependentSubject = {space, subject};
            if (resolved.type != error)
                recordReflection(segment.name->at.source, {space, interner.text(segment.name->symbol), resolved.kind,
                    subject, resolved.type, resolved.value, resolved.pack ? std::optional{resolved.pack->length} : std::nullopt});
            return resolved;
        }

        inline Reflection readNamespaceItem(FileID file, TypeOrExpr base, const PathSegment& segment, ReflectionSpace space,
                                            ID& subject, const NameUse* qualifier) {
            const auto word = interner.text(segment.name->symbol);
            const auto at = segment.name->at.source;
            const auto* item = reflectionItem(space, word);
            if (!item) return {ReflectionKind::Value, fail(at, "resolve.reflection-item",
                "The reflection namespace has no item named " + diagnosticCode(word) + ".")};
            const auto kind = item->kind;
            const auto invalid = [&](const char* code, std::string message) -> Reflection { return {kind, fail(at, code, std::move(message))}; };
            if (segment.arguments) return invalid("type.argument-count", "Reflection items take no compile-time arguments.");
            if (const auto handle = pathSubjectHandle(file, base)) {
                if (handle->owner == error) return {kind, error};
                if (handle->binding && qualifier) return {kind, fail(qualifier->range, "type.handle-item", "A reflection handle has no namespace.")};
                return invalid("type.handle-item", "A reflection handle has no namespace.");
            }
            const bool duplicationPolicy = space == ReflectionSpace::Type && (word == "dup_auto" || word == "dup_void");
            if (duplicationPolicy) {
                const auto declaration = checker().bareTypeDeclaration(file, base);
                if (genericDeclaration(declaration)) return invalid("own.dup-type", "Use a concrete instantiation for this `dup` query.");
            }
            const auto* expr = std::get_if<ExprID>(&base);
            const auto written = space == ReflectionSpace::Type && expr && voidOperand(file, *expr)
                ? checker().typeArgument(file, *expr) : reflectionSubject(file, base);
            const auto owner = result.table.valueType(written);
            subject = owner;
            if (owner == error) return {kind, error};
            const auto& shape = result.table[owner];
            const auto form = shape.form;
            const bool trait = reflectedTrait(owner);
            if (trait && space != ReflectionSpace::Trait)
                return invalid("type.trait-reflection", "A trait only has the `trait` reflection namespace.");
            if (duplicationPolicy && (evaluatingDupCondition || concreteType(owner))) {
                if (hasCompoundHole(owner)) return {kind, unknownHoleOperation()};
                const auto cycles = dupCycleFailures;
                const auto mode = reflectedDuplication(owner);
                if (cycles != dupCycleFailures) return {kind, error};
                if (mode == DupMode::Dependent || (word == "dup_void" && mode == DupMode::NonImplicit))
                    return {.kind = kind, .type = result.table.primitive("bool"), .unevaluated = shortCircuited};
                return reflectionBool(mode == (word == "dup_auto" ? DupMode::Implicit : DupMode::Disabled));
            }
            if (!concreteType(owner)) return {kind, deferred};
            const auto* members = membersOf(owner);
            const bool enumeration = members && members->enumeration;
            const auto pack = [&](HandleKind k, std::size_t count) -> Reflection { return {kind, owner, HandlePack{k, owner, count}}; };
            if (space == ReflectionSpace::Enum) {
                if (!enumeration) return invalid("type.enum-reflection", "This type is not an enum.");
                if (word == "variants") return pack(HandleKind::Variant, members->variants.size());
                if (word == "TagType") return {kind, ensureEnumTag(owner)};
                const auto tag = reflectedEnumTag(owner, at);
                if (tag.index <= inferred.index) return {kind, tag};
                const auto signature = checker().callableType({TypeForm::Closure, {}, {tag, owner}, {false}});
                SemanticType value{TypeForm::ValueArgument, {}, {signature}};
                value.function = ConstantFunction{{}, {}, false, {}, ConstantFunction::Builtin::EnumTag};
                return {kind, signature, {}, result.table.intern(std::move(value))};
            }
            if (space == ReflectionSpace::Trait && !trait && form != TypeForm::Function)
                return invalid("type.trait-reflection", "The `trait` reflection namespace requires a trait.");
            const bool complete = !incompleteCType(owner);
            const auto separator = shape.name.rfind(':');
            auto name = std::string_view(shape.name).substr(separator == std::string::npos ? 0 : separator + 1);
            if (shape.declaration)
                if (const auto alias = index.cImports.recordNames.find(*shape.declaration); alias != index.cImports.recordNames.end())
                    name = alias->second;
            const bool named = !name.empty() && (space == ReflectionSpace::Trait ? form == TypeForm::Trait
                : form == TypeForm::Primitive || form == TypeForm::Nominal);
            if (word == "is_named") return reflectionBool(named);
            if (word == "name" || word == "module" || word == "args") {
                if (!named) return invalid("type.reflection-name", "Only a named subject has a " + diagnosticCode(word) + " item.");
                if (word == "module") return reflectionText(reflectionModule(shape));
                if (word == "args") return pack(HandleKind::Argument, shape.declaration ? reflectionArgumentCount(owner) : 0);
                return reflectionText(name);
            }
            const bool nullable = form == TypeForm::Nullable;
            const auto& peeled = result.table[nullable ? shape.parts.front() : owner];
            const auto pointedTrait = result.table.pointedTrait(owner);
            const bool pointer = peeled.form == TypeForm::Pointer && pointedTrait == deferred;
            const bool compound = members && !enumeration && complete;
            const bool closure = peeled.form == TypeForm::Closure;
            const bool function = form == TypeForm::Function;
            const bool iterator = form == TypeForm::Iterator;
            const bool range = form == TypeForm::Range || form == TypeForm::InclusiveRange;
            if (word == "is_mutable") return reflectionBool(written != owner);
            if (word == "is_nullable") return reflectionBool(nullable);
            if (word == "is_array") return reflectionBool(form == TypeForm::Array);
            if (word == "is_slice") return reflectionBool(form == TypeForm::Slice);
            if (word == "is_pointer") return reflectionBool(pointer);
            if (word == "is_trait_pointer") return reflectionBool(pointedTrait != deferred);
            if (word == "is_enum") return reflectionBool(enumeration);
            if (word == "is_compound") return reflectionBool(compound);
            if (word == "is_closure") return reflectionBool(closure);
            if (word == "is_function") return reflectionBool(function);
            if (word == "is_iterator") return reflectionBool(iterator);
            if (word == "is_range") return reflectionBool(range);
            if (word == "is_inclusive" && range) return reflectionBool(form == TypeForm::InclusiveRange);
            if (word == "ElementType") {
                if (pointer || form == TypeForm::Array || form == TypeForm::Slice || range) return {kind, peeled.parts.front()};
                return invalid("type.array-reflection", "`ElementType` requires an array, slice, pointer to a type, or range.");
            }
            if (word == "len") {
                if (form == TypeForm::Array && shape.length) return reflectionCount(*shape.length);
                return invalid("type.array-reflection", "`len` requires an array type.");
            }
            if (word == "ElementTrait" && pointedTrait != deferred) return {kind, pointedTrait};
            if (word == "is_element_mutable" && pointedTrait != deferred) return reflectionBool(peeled.parts.front() != pointedTrait);
            if (word == "fields" && (compound || range)) return pack(HandleKind::Field, range ? 2 : members->fields.size());
            if (word == "params" && (closure || function)) return pack(HandleKind::Parameter, peeled.parts.size() - 1);
            if (word == "captures" && closure) return pack(HandleKind::Capture, peeled.captures.size());
            if (word == "YieldType" && iterator) return {kind, shape.parts.front()};
            if ((word == "ReturnType" || word == "is_noreturn") && (closure || function || iterator)) {
                const auto returned = iterator ? shape.parts.back() : peeled.parts.front();
                if (word == "is_noreturn") return reflectionBool(result.table[returned].name == "^");
                return {kind, returned};
            }
            if (word == "needs_destroy") return reflectionBool(reflectionNeedsDestroy(owner));
            if (word == "size" || word == "align") {
                if (hasCompoundHole(owner)) return {kind, unknownHoleOperation()};
                if (!complete) return {kind, valueTypeAt(owner, at)};
                const auto layout = checkedLayout(owner, at);
                if (layout.oversized) return {kind, error};
                if (layout.value) return reflectionCount(word == "size" ? layout.value->size : layout.value->alignment);
                return {kind, result.table.primitive("usize"), {}, {}, owner};
            }
            if (word == "fields") return invalid("type.fields-reflection", "The `fields` item requires a compound type.");
            return invalid("type.reflection-prerequisite", "This type has no " + diagnosticCode(word) + " item.");
        }

        inline std::optional<HandlePack> reflectionPack(FileID file, TypeOrExpr operand) {
            const auto* name = operandName(file, operand);
            if (!name || name->target.kind != "reflection-pack" || !name->target.reflection) return {};
            const auto kind = reflectionPackKind(name->target.reflection->name);
            if (!kind) return {};
            return std::visit([&](auto id) -> std::optional<HandlePack> {
                const auto pack = [&](const auto* path) -> std::optional<HandlePack> {
                    if (!path) return {};
                    for (const auto ns : {"type", "enum", "trait"}) if (const auto base = reflectionBase(file, path->base, ns)) {
                        const auto item = namespaceItem(file, *base, path->segment, *reflectionSpace(ns));
                        auto pack = item.pack.value_or(HandlePack{*kind, item.type});
                        if (*kind == HandleKind::Variant && pack.owner != error) {
                            const auto subject = item.dependentSubject ? item.dependentSubject->second : pack.owner;
                            const auto* expr = std::get_if<ExprID>(&*base);
                            pack.variantPattern = current && expr && !checker().namesType(file, *expr)
                                ? checker().expressionPattern(file, *expr) : checker().writtenPattern(file, *base, subject);
                        }
                        return pack;
                    }
                    return {};
                };
                if constexpr (std::is_same_v<decltype(id), ExprID>)
                    return pack(std::get_if<PathExpr>(&ast(file).exprs[ungroup(file, id).index].syntax));
                else {
                    const auto& syntax = ast(file).types[id.index].syntax;
                    if (const auto* group = std::get_if<GroupType>(&syntax)) return reflectionPack(file, group->type);
                    if (const auto* wrapped = std::get_if<NamedType>(&syntax); wrapped && !wrapped->arguments) return {};
                    return pack(std::get_if<PathType>(&syntax));
                }
            }, operand);
        }

        inline std::optional<HandlePack> reflectionPack(FileID file, const NameUse& use) {
            if (const auto* expr = std::get_if<ExprID>(&use.node)) return reflectionPack(file, *expr);
            if (const auto* type = std::get_if<TypeID>(&use.node)) return reflectionPack(file, *type);
            return {};
        }

        inline ReflectionSelection reflectionSelection(Handle handle) {
            ReflectionSelection selected{handle.kind, handle.index};
            if (handle.owner.index > inferred.index) {
                const auto& owner = result.table[handle.owner];
                if (const auto field = rangeFieldName(handle); !field.empty()) {
                    selected.name = interner.find(field);
                    selected.memberType = owner.parts.front();
                } else if (handle.kind == HandleKind::Field || handle.kind == HandleKind::Variant) {
                    selected.member = handleMember(handle);
                    const auto ref = *selected.member;
                    if (handle.kind == HandleKind::Field) {
                        if (const auto& name = fieldBinding(ref).name; name && !ref.fieldElement) selected.name = name->symbol;
                    } else {
                        const auto& item = variantItem(ref);
                        if (item.name) selected.name = item.name->symbol;
                        if (!item.payload) selected.memberType = result.table.primitive("void");
                    }
                } else if (handle.kind == HandleKind::Argument) {
                    selected.argument = reflectionArgument(handle).first;
                    const auto& arg = result.table[*selected.argument];
                    selected.memberType = arg.form == TypeForm::ValueArgument ? arg.parts.front() : *selected.argument;
                } else {
                    const auto& callable = owner.form == TypeForm::Nullable ? result.table[owner.parts.front()] : owner;
                    if (handle.kind == HandleKind::Parameter) {
                        selected.memberType = callable.parts[handle.index + 1];
                        selected.voidContract = handle.index < callable.transfers.size() && callable.transfers[handle.index];
                    } else selected.memberType = callable.captures[handle.index];
                }
            }
            selected.binding = handle.binding;
            selected.origin = handle.origin;
            return selected;
        }

        inline void completeReflectionFacts() {
            // Display metadata may be collected while a field or payload is being
            // checked. Read its finished type without making it a query prerequisite.
            for (auto& [file, uses] : result.reflections) for (auto& [at, facts] : uses) for (auto& fact : facts) {
                if (!fact.selection || !fact.selection->member) continue;
                auto& selected = *fact.selection;
                const auto ref = *selected.member;
                if (selected.kind == HandleKind::Field) {
                    const auto found = result.fieldTypes.find({fact.owner, ref.file, ref.declaration.index, ref.declarator, ref.fieldElement});
                    if (found != result.fieldTypes.end()) selected.memberType = found->second;
                } else if (const auto& item = variantItem(ref); item.payload) {
                    const auto owner = result.enums.find(fact.owner);
                    if (owner == result.enums.end()) continue;
                    const auto found = owner->second.payloadTypes.find({ref.file, item.payload->index});
                    if (found != owner->second.payloadTypes.end()) selected.memberType = found->second;
                }
            }
        }

        inline void recordReflectionHandle(SourceRange at, Handle handle) {
            if (handle.owner.index <= inferred.index) return;
            recordReflection(at, {.owner = handle.owner, .selection = reflectionSelection(handle)});
        }

        inline std::optional<Handle> reflectionHandle(FileID file, TypeOrExpr operand) {
            const auto handle = readReflectionHandle(file, operand);
            if (!handle || speculative) return handle;
            auto at = operandRange(file, operand);
            if (handle->origin && handle->origin->end < at.end && !handle->binding)
                at.begin = handle->origin->end;
            else if (const auto* use = operandName(file, operand)) at = use->range;
            recordReflectionHandle(at, *handle);
            return handle;
        }

        inline std::optional<Handle> readReflectionHandle(FileID file, TypeOrExpr operand, bool knownIndexOnly = false) {
            return std::visit([&](auto id) -> std::optional<Handle> {
                const auto indexed = [&](TypeOrExpr base, ExprID index, bool slice) -> std::optional<Handle> {
                    const auto* name = operandName(file, base);
                    if (!name || name->expansion) return {};
                    const auto pack = reflectionPack(file, base);
                    if (!pack) return {};
                    if (pack->owner.index <= inferred.index) return (*pack)[0];
                    const auto at = ast(file).exprs[index.index].source;
                    if (slice) return Handle{pack->kind, fail(at, "type.pack-index", "A reflection pack cannot be sliced.")};
                    const auto type = checker().constantExpression(file, index, fixedType(result.table.primitive("usize")));
                    if (type.index <= inferred.index) return Handle{pack->kind, type};
                    const auto bits = record(file, index).constantBits;
                    if (!bits && knownIndexOnly) return Handle{pack->kind, deferred};
                    if (!bits || *bits >= pack->length) return Handle{pack->kind,
                        fail(at, "type.pack-index", "Expected a compile-time index within this reflection pack.")};
                    auto selected = (*pack)[static_cast<std::size_t>(*bits)];
                    selected.origin = operandRange(file, base);
                    return selected;
                };
                const auto direct = [&](const auto* path) -> std::optional<Handle> {
                    const auto* name = operandName(file, id);
                    if (!name) return {};
                    if (name->target.binding) {
                        const auto& location = *name->target.binding;
                        if (const auto found = loopHandles.find({location.file, location.begin}); found != loopHandles.end()) return found->second;
                        const auto& bindings = names.at(location.file).reflectionBindings;
                        if (const auto found = bindings.find(location.begin); found != bindings.end())
                            return Handle{found->second.kind, deferred, 0, location, found->second.pack};
                    }
                    if (name->target.kind == "reflection-pack") {
                        if (!name->expansion) return {};
                        const auto pack = reflectionPack(file, id);
                        if (!pack) return {};
                        if (pack->owner.index <= inferred.index) return (*pack)[0];
                        const auto element = selectedPackElement(*name);
                        auto selected = element && *element < pack->length ? (*pack)[*element] : Handle{pack->kind, deferred};
                        selected.origin = name->range;
                        return selected;
                    }
                    if (!path || !path->segment.name || (name->target.kind != "field" && name->target.kind != "variant"
                        && name->target.kind != "type-dependent")) return {};
                    const TypeOrExpr base = path->base;
                    if (pathSubjectHandle(file, base)) return {};
                    const auto owner = reflectionType(file, base);
                    if (!concreteType(owner)) {
                        if (name->target.kind == "field" || name->target.kind == "variant")
                            return Handle{name->target.kind == "field" ? HandleKind::Field : HandleKind::Variant, owner == error ? error : deferred};
                        return {};
                    }
                    const auto* members = membersOf(owner);
                    if (!members) return {};
                    const auto found = members->names.find(path->segment.name->symbol);
                    if (found == members->names.end() || (found->second.kind != "field" && found->second.kind != "variant")) return {};
                    const auto* ref = identityOf(found->second);
                    const auto& items = members->enumeration ? members->variants : members->fields;
                    const auto selected = std::ranges::find(items, *ref);
                    if (selected == items.end()) return {};
                    return Handle{members->enumeration ? HandleKind::Variant : HandleKind::Field, owner,
                        static_cast<std::size_t>(selected - items.begin())};
                };
                if constexpr (std::is_same_v<decltype(id), ExprID>) {
                    const auto& syntax = ast(file).exprs[id.index].syntax;
                    if (const auto* group = std::get_if<GroupExpr>(&syntax)) return reflectionHandle(file, group->expression);
                    if (const auto* access = std::get_if<IndexExpr>(&syntax)) return indexed(access->operand, access->index, access->slice);
                    if (const auto* wrap = std::get_if<TypeOperandExpr>(&syntax)) return reflectionHandle(file, wrap->type);
                    return direct(std::get_if<PathExpr>(&syntax));
                } else {
                    const auto& syntax = ast(file).types[id.index].syntax;
                    if (const auto* group = std::get_if<GroupType>(&syntax)) return reflectionHandle(file, group->type);
                    if (const auto* array = std::get_if<ArrayType>(&syntax); array && array->length)
                        return indexed(array->element, *array->length, false);
                    return direct(std::get_if<PathType>(&syntax));
                }
            }, operand);
        }

        inline std::optional<Handle> pathSubjectHandle(FileID file, TypeOrExpr operand) {
            const auto handle = reflectionHandle(file, operand);
            if (handle && handle->kind == HandleKind::Variant) {
                if (const auto* expr = std::get_if<ExprID>(&operand); expr && ungroup(file, *expr) != *expr) return {};
                if (const auto* type = std::get_if<TypeID>(&operand);
                    type && std::holds_alternative<GroupType>(ast(file).types[type->index].syntax)) return {};
            }
            return handle;
        }

        inline bool selectedVariantSyntax(FileID file, ExprID expr) const {
            const auto inner = ungroup(file, expr);
            if (inner == expr) return false;
            const auto* name = use(file, inner);
            return indexedReflection(file, inner) || (name && (name->target.kind == "reflection-pack"
                || (name->target.binding && loopHandles.contains({name->target.binding->file, name->target.binding->begin}))));
        }

        inline DeclarationRef handleMember(Handle handle) {
            const auto* members = membersOf(handle.owner);
            return handle.kind == HandleKind::Field ? members->fields.at(handle.index) : members->variants.at(handle.index);
        }

        inline ID variantHandlePayload(Handle handle, SourceRange at) {
            const auto ref = handleMember(handle);
            const auto& variant = variantItem(ref);
            return variant.payload ? checker().specializeType(handle.owner, checker().type(ref.file, *variant.payload), at)
                : result.table.primitive("void");
        }

        inline std::optional<std::pair<DeclarationRef, ID>> reflectedField(FileID file, TypeOrExpr operand) {
            const auto handle = reflectionHandle(file, operand);
            if (!handle || handle->kind != HandleKind::Field) return {};
            if (handle->owner.index <= inferred.index) return std::pair{DeclarationRef{}, handle->owner};
            return std::pair{handleMember(*handle), handle->owner};
        }

        inline Reflection handleItem(Handle handle, const PathSegment& segment) {
            const auto word = interner.text(segment.name->symbol);
            const auto at = segment.name->at.source;
            const auto* item = reflectionHandleItem(handle.kind, word);
            const auto kind = item ? item->kind : ReflectionKind::Value;
            const auto owner = handle.owner;
            const auto& shape = result.table[owner];
            if (owner == error) return {kind, owner};
            const auto invalid = [&](const char* code, std::string message) -> Reflection { return {kind, fail(at, code, std::move(message))}; };
            if (segment.arguments) return invalid("type.argument-count", "Reflection items take no compile-time arguments.");
            if (!item) return invalid("type.handle-item", "This " + std::string(handleKindName(handle.kind)) + " handle has no " + diagnosticCode(word) + " item.");
            if (owner.index <= inferred.index) return {kind, owner};
            if (word == "index") return reflectionCount(handle.index);
            if (const auto field = rangeFieldName(handle); !field.empty()) {
                if (word == "Type") return {kind, shape.parts.front()};
                if (word == "is_named" || word == "is_public") return reflectionBool(true);
                if (word == "name") return reflectionText(field);
                if (word == "has_default") return reflectionBool(false);
                if (word == "default_value") return invalid("type.field-default", "This field has no default value.");
                if (word == "offset") {
                    const auto layout = checkedLayout(owner, at);
                    if (layout.value) return reflectionCount(layout.value->offsets.at(handle.index));
                    return {kind, layout.oversized ? error : deferred};
                }
            }
            if (handle.kind == HandleKind::Field) {
                const auto ref = handleMember(handle);
                const auto& field = fieldBinding(ref);
                const auto& name = field.name;
                if (word == "Type") return {kind, checker().concreteField(owner, ref, at)};
                if (word == "has_default" || word == "default_value") {
                    const auto element = checker().concreteField(owner, ref, at);
                    if (element.index <= inferred.index) return {kind, element};
                    const bool hasDefault = !ref.fieldElement && (field.initializer
                        || result.table[element].name == "void" || index.cImports.translatedFiles.contains(ref.file));
                    if (word == "has_default") return reflectionBool(hasDefault);
                    if (!hasDefault) return invalid("type.field-default", "This field has no default value.");
                    const auto value = checker().fieldDefault(ref, owner, element, at);
                    if (value.index <= inferred.index) return {kind, value};
                    return {kind, element, {}, value};
                }
                if (word == "is_named") return reflectionBool(name && !ref.fieldElement);
                if (word == "name") {
                    if (name && !ref.fieldElement) return reflectionText(interner.text(name->symbol));
                    return invalid("type.field-name", "An element of a field pack has no name.");
                }
                if (word == "is_public") {
                    const auto& visibility = membersOf(owner)->fieldVisibility;
                    const auto found = name ? visibility.find(name->symbol) : visibility.end();
                    return reflectionBool(found != visibility.end() && interner.text(found->second) == "public");
                }
                if (word == "offset") {
                    const auto layout = checkedLayout(owner, at);
                    if (layout.oversized) return {kind, error};
                    if (layout.value && handle.index < layout.value->offsets.size()) return reflectionCount(layout.value->offsets[handle.index]);
                    return invalid("type.field-reflection", "The compiler could not determine the layout of this field.");
                }
            }
            if (handle.kind == HandleKind::Variant) {
                const auto ref = handleMember(handle);
                const auto& variant = variantItem(ref);
                if (word == "name" && variant.name) return reflectionText(interner.text(variant.name->symbol));
                if (word == "PayloadType") return {kind, variantHandlePayload(handle, at)};
                if (word == "tag") {
                    const auto tag = reflectedEnumTag(owner, at);
                    if (tag.index <= inferred.index) return {kind, tag};
                    if (const auto bits = reflectedDiscriminant(owner, {ref.file, ref.declaration.index, ref.declarator}))
                        return reflectionBits(tag, *bits);
                    return {kind, error};
                }
            }
            if (handle.kind == HandleKind::Argument) {
                const auto [arg, parameter] = reflectionArgument(handle);
                if (word == "parameter_index") return reflectionCount(parameter);
                const bool value = result.table[arg].form == TypeForm::ValueArgument;
                const bool trait = reflectedTrait(arg);
                if (word == "is_value") return reflectionBool(value);
                if (word == "is_trait") return reflectionBool(trait);
                if (word == "is_type") return reflectionBool(!value && !trait);
                if (word == "Type" && !value && !trait) return {kind, arg};
                if (word == "Trait" && trait) return {kind, arg};
                if (word == "value" && value) return {kind, result.table[arg].parts.front(), {}, arg};
            }
            if (handle.kind == HandleKind::Parameter || handle.kind == HandleKind::Capture) {
                const auto& callable = shape.form == TypeForm::Nullable ? result.table[shape.parts.front()] : shape;
                const bool parameter = handle.kind == HandleKind::Parameter;
                if (word == "Type") return {kind, parameter ? callable.parts[handle.index + 1] : callable.captures[handle.index]};
                if (word == "is_void_contract") return reflectionBool(parameter && handle.index < callable.transfers.size() && callable.transfers[handle.index]);
            }
            return invalid("type.handle-item", "This " + std::string(handleKindName(handle.kind)) + " handle has no " + diagnosticCode(word) + " item.");
        }

        inline void inspectDefinitionReflection(FileID file, TypeOrExpr id, const std::vector<SourceRange>& frames, std::size_t depth) {
            if (depth < frames.size()) {
                if (const auto expanded = checker().expand(frames[depth]))
                    for (const auto& frame : *expanded)
                        inExpansion(frame, [&] { inspectDefinitionReflection(file, id, frames, depth + 1); });
                return;
            }
            std::visit([&](auto node) {
                if constexpr (std::is_same_v<decltype(node), ExprID>) {
                    if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[node.index].syntax))
                        resolveReflection(file, path->base, path->segment);
                    else if (const auto* index = std::get_if<IndexExpr>(&ast(file).exprs[node.index].syntax);
                        index && !checker().dependsOnParameter(ast(file).exprs[index->index.index].source))
                        readReflectionHandle(file, id, true);
                } else {
                    if (const auto* path = std::get_if<PathType>(&ast(file).types[node.index].syntax))
                        resolveReflection(file, path->base, path->segment);
                    else if (const auto* array = std::get_if<ArrayType>(&ast(file).types[node.index].syntax);
                        array && array->length && !checker().dependsOnParameter(ast(file).exprs[array->length->index].source))
                        readReflectionHandle(file, id, true);
                }
            }, id);
        }

        inline std::optional<Reflection> resolveReflection(FileID file, TypeOrExpr base, const PathSegment& segment) {
            if (!segment.name) return {};
            const auto word = interner.text(segment.name->symbol);
            const auto at = segment.name->at.source;
            for (const auto ns : {"type", "enum", "trait"}) {
                if (const auto subject = reflectionBase(file, base, ns)) {
                    const auto* qualifier = operandName(file, base);
                    if (const auto* name = operandName(file, *subject); name && !name->expansion) {
                        const auto pack = name->target.kind == "pack" ? "A parameter pack"
                            : name->target.kind == "reflection-pack" ? "A reflection pack" : nullptr;
                        if (pack) {
                            return Reflection{ReflectionKind::Value, fail(qualifier ? qualifier->range : at,
                                "type.pack-item", std::string(pack) + " only has the item `len`.")};
                        }
                    }
                    return namespaceItem(file, *subject, segment, *reflectionSpace(ns), qualifier);
                }
            }
            if (const auto handle = pathSubjectHandle(file, base)) {
                const auto item = handleItem(*handle, segment);
                if (item.type != error && handle->owner.index > inferred.index)
                    recordReflection(at, {.item = word, .kind = item.kind, .owner = handle->owner,
                        .type = item.type, .value = item.value, .selection = reflectionSelection(*handle)});
                return item;
            }
            const auto* name = operandName(file, base);
            if (name && !name->expansion) if (const auto pack = reflectionPack(file, base)) {
                if (pack->owner == error) return Reflection{ReflectionKind::Value, error};
                if (word == "len") {
                    if (segment.arguments) return Reflection{ReflectionKind::Value,
                        fail(at, "type.argument-count", "Reflection items take no compile-time arguments.")};
                    if (pack->owner.index <= inferred.index) return Reflection{ReflectionKind::Value, pack->owner};
                    const auto length = reflectionCount(pack->length);
                    recordReflection(at, {.item = word, .owner = pack->owner, .type = length.type, .value = length.value});
                    return length;
                }
                return Reflection{ReflectionKind::Value, fail(at, "type.pack-item", "A reflection pack only has the item `len`.")};
            }
            return {};
        }
    };
} // namespace AOO::Frontend