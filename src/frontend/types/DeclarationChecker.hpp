#pragma once

#include "MemberChecker.hpp"

namespace AOO::Frontend {
    template<typename Derived>
    struct DeclarationChecker : MemberChecker<TypeChecker> {
        using MemberChecker<TypeChecker>::MemberChecker;

    protected:
        inline Derived& checker() { return static_cast<Derived&>(*this); }

        inline void checkLayout(ID value, std::set<ID>& inspected, std::set<ID>& visiting) {
            const auto* members = membersOf(value);
            if (!members || !members->completeBody || inspected.contains(value)) return;
            visiting.insert(value);
            const auto inspect = [&](this const auto& self, ID child, SourceRange at) -> void {
                child = result.table.valueType(child);
                const auto& shape = result.table[child];
                if (shape.form == TypeForm::Array) {
                    if (shape.length != 0) self(shape.parts.front(), at);
                    return;
                }
                if (shape.form == TypeForm::Closure) {
                    for (auto capture : shape.captures) self(capture, at);
                    return;
                }
                if (shape.form != TypeForm::Nominal || rejectedTypes.contains(child)) return;
                if (visiting.contains(child)) {
                    fail(at, "type.recursive-layout", "This field, payload or capture would make the value contain itself.");
                    return;
                }
                checkLayout(child, inspected, visiting);
            };
            std::set<std::size_t> fieldNames;
            for (auto field : members->fields) {
                const auto& item = fieldBinding(field);
                if (result.table[value].parts.empty() && item.name && !fieldNames.insert(item.name->symbol.index).second)
                    fail(item.name->at.source, "type.duplicate-field", "This field name is already declared.");
                const auto id = std::get<FieldDecl>(syntaxOf(field)).type;
                if (validateMemberAlias(value, field.file, id))
                    inspect(concreteField(value, field, item.at.source), item.at.source);
            }
            if (members->enumeration) for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                const auto ref = *identityOf(target);
                const auto& variant = variantItem(ref);
                if (variant.payload && validateMemberAlias(value, ref.file, *variant.payload))
                    inspect(specializeType(value, type(ref.file, *variant.payload), variant.at.source), variant.at.source);
            }
            visiting.erase(value);
            inspected.insert(value);
        }

        inline std::pair<ID, std::optional<std::uint64_t>> enumDiscriminant(DeclarationRef declaration, ExprID expression, ID owner, ID tag) {
            const auto file = declaration.file;
            const auto at = ast(file).exprs[expression.index].source;
            const auto check = [&] {
                const auto type = checker().expression(file, expression, fixedType(tag == inferred ? deferred : tag));
                return std::pair{type, record(file, expression).constantBits};
            };
            if (result.table[owner].parts.empty() || !dependsOnParameter(at)) return check();

            // A parameter-dependent tag belongs to this nominal instance.
            FunctionInstance evaluation{at, declaration.declaration, result.table[owner].parts, {}, {}};
            evaluation.owner = owner;
            auto* caller = std::exchange(current, &evaluation);
            auto callerScope = std::exchange(local, {});
            constantCallers.push_back({caller, currentID, &callerScope});
            const auto value = check();
            constantCallers.pop_back();
            local = std::move(callerScope);
            current = caller;
            return value;
        }

        inline void checkEnum(DeclarationRef declaration, const EnumDecl& decl, ID enumType) {
            const auto file = declaration.file;
            const auto* members = membersOf(enumType);
            if (!members || !members->completeBody || decl.body.variants.empty() || result.enums.contains(enumType)) return;
            const auto tag = enumTag(*members);
            auto& layout = result.enums[enumType];
            layout.tag = tag;
            const bool untagged = result.table[tag].name == "void";
            if (!untagged && tag != inferred && !result.table[tag].name.starts_with('u')) {
                if (decl.tagType) fail(ast(file).types[decl.tagType->index].source, "type.enum-tag", "An enum tag must be unsigned or `void`.");
                return;
            }
            const unsigned width = tag == inferred || untagged ? 64 : TypeTable::width(result.table[tag].name);
            if (!width) return;
            const auto max = IntegerValue{width, false}.mask();
            std::set<std::uint64_t> used;
            std::optional<std::uint64_t> next{0};
            bool overflow = false;
            std::optional<SourceRange> second;
            std::size_t successes = 0;
            bool failing = false;
            for (std::size_t i = 0; i < decl.body.variants.size(); ++i) {
                const auto& entry = decl.body.variants[i];
                const auto* item = std::get_if<Variant>(&entry);
                if (!item) {
                    failing = true;
                    if (successes != 1) fail(second.value_or(std::get<FailureSection>(entry).at.source), "type.enum-success", "A failure section requires exactly one success variant.");
                    continue;
                }
                if (std::ranges::find(members->variants, DeclarationRef{file, declaration.declaration, i}) == members->variants.end()) continue;
                if (!failing && ++successes == 2) second = item->at.source;
                if (untagged) {
                    if (!item->payload || item->tag || failing) fail(item->at.source, "type.untagged-variant", "An untagged variant requires a payload and cannot have a discriminant or be a failure.");
                    continue;
                }
                if (item->tag) {
                    overflow = false;
                    next.reset();
                    const auto [t, value] = enumDiscriminant(declaration, *item->tag, enumType, tag);
                    if (t == error || t == deferred) { next.reset(); continue; }
                    if (!result.table[t].name.starts_with('u')) { fail(item->at.source, "type.enum-tag", "A discriminant must be unsigned."); continue; }
                    next = value;
                    if (!next) {
                        failConstant(file, *item->tag, {"type.enum-constant", "A discriminant must be compile-time known.", item->at.source});
                        continue;
                    }
                }
                if (!next) {
                    if (overflow) fail(item->at.source, "type.enum-overflow", "The discriminant exceeds the tag range.");
                    continue;
                }
                if (!used.insert(*next).second) fail(item->at.source, "type.enum-discriminant", "Another variant has the same discriminant.");
                layout.discriminants.emplace_back(DeclarationRef{file, declaration.declaration, i}, *next);
                overflow = *next == max;
                if (overflow) next.reset();
                else ++*next;
            }
            if (tag == inferred && !used.empty()) {
                const auto largest = *used.rbegin();
                for (const auto bits : {8u, 16u, 32u, 64u}) {
                    if (largest > IntegerValue{bits, false}.mask()) continue;
                    layout.tag = result.table.primitive("u" + std::to_string(bits));
                    break;
                }
            }
            // Payload types can refer to discriminants of this enum.
            for (const auto& entry : decl.body.variants)
                if (const auto* item = std::get_if<Variant>(&entry); item && item->payload) {
                    const auto written = type(file, *item->payload);
                    checker().checkVoidStorage(file, *item->payload, written, "variant payload");
                    layout.payloadTypes[{file, item->payload->index}] = specializeType(enumType, written, item->at.source);
                }
            if (!untagged) return;
            for (auto member : members->destructors)
                fail(ast(member.file).decls[member.declaration.index].source, "type.untagged-destructor", "An enum without a tag cannot declare a destructor.");
            for (auto member : members->duplications) {
                const auto& node = ast(member.file).decls[member.declaration.index];
                const auto& dup = std::get<DupDecl>(node.syntax);
                if (dup.mode && interner.text(*dup.mode) == "void")
                    fail(node.source, "type.untagged-dup", "An enum without a tag cannot remove implicit duplication.");
            }
            duplication(enumType);
        }

        inline ID leastVisibleType(ID type, std::map<ID, ID>& visited) {
            const auto [memo, fresh] = visited.emplace(type, type);
            if (!fresh || typeVisibility(type) == Visibility::Private) return memo->second;
            const auto& shape = result.table[type];
            if (shape.form == TypeForm::AliasDeclaration) {
                const auto ref = declarationOf(type);
                const auto& alias = std::get<AliasDecl>(syntaxOf(ref));
                auto& definition = typeAlias(ref, *alias.parameters);
                if (definition.parameters) {
                    const auto at = ast(ref.file).types[alias.target.index].source;
                    return memo->second = leastVisibleType(aliasTarget(ref, alias, definition, definition.parameters->parameters, at), visited);
                }
            }
            auto least = type;
            auto check = [&](ID part) {
                const auto candidate = leastVisibleType(part, visited);
                if (typeVisibility(candidate) < typeVisibility(least)) least = candidate;
            };
            for (auto part : shape.parts) check(part);
            for (auto capture : shape.captures) check(capture);
            return memo->second = least;
        }

        inline void interfaceType(Visibility visibility, ID type, SourceRange at, std::string_view owner = "This declaration") {
            std::map<ID, ID> visited;
            const auto least = leastVisibleType(type, visited);
            const auto level = typeVisibility(least);
            if (level >= visibility) return;
            const auto declaration = declarationOf(least);
            const auto& uses = names.at(at.file).uses;
            if (const auto use = std::ranges::find_if(uses, [&](const NameUse& use) {
                const auto* ref = identityOf(use.target);
                return at.begin <= use.range.begin && use.range.end <= at.end && ref && *ref == declaration;
            }); use != uses.end()) at = use->range;
            if (!reportedInterfaces.insert(at).second) return;
            const auto name = result.table[least].name;
            fail(at, "type.interface-visibility", std::string(owner) + " is " + std::string(visibilityName(visibility))
                + ", but " + diagnosticCode(name) + " is " + std::string(visibilityName(level)) + ".",
                "Increase the visibility of " + diagnosticCode(name) + " or lower the visibility of the declaration.",
                {{typeDeclarationSite(declaration), "Type or trait declared here"}});
        }

        inline void writtenInterfaceType(FileID file, Visibility visibility, std::optional<TypeID> written, bool pack = false) {
            if (!written) return;
            const auto previous = std::exchange(readingPackPattern, pack);
            const auto resolved = type(file, *written);
            readingPackPattern = previous;
            interfaceType(visibility, resolved, ast(file).types[written->index].source);
        }

        inline void parameterInterfaceType(FileID file, Visibility visibility, const Parameter& parameter) {
            if (parameter.type)
                interfaceType(visibility, runtimeParameterType(file, parameter), ast(file).types[parameter.type->index].source);
        }

        inline void interfaceParameters(FileID file, Visibility visibility, const std::optional<ComptimeParameterList>& parameters) {
            if (!parameters) return;
            for (const auto& parameter : parameters->items) {
                writtenInterfaceType(file, visibility, parameter.constraint);
                if (!parameter.category) continue;
                const auto category = interner.text(*parameter.category);
                if (category != "type" && category != "enum" && category != "trait") continue;
                for (const auto& operand : parameter.defaults) {
                    const auto at = std::visit([&](auto id) {
                        if constexpr (std::is_same_v<decltype(id), TypeID>) return ast(file).types[id.index].source;
                        else return ast(file).exprs[id.index].source;
                    }, operand);
                    interfaceType(visibility, category == "trait" ? traitOperand(file, operand) : typeArgument(file, operand), at);
                }
            }
        }

        inline void memberInterfaces(FileID file, Visibility visibility, const std::vector<DeclID>& members, bool defaultPublic) {
            bool section = defaultPublic;
            for (auto id : members) {
                bool shared = section;
                if (const auto* wrapper = std::get_if<MemberDecl>(&ast(file).decls[id.index].syntax)) {
                    if (wrapper->visibility) shared = interner.text(*wrapper->visibility) == "public";
                    id = wrapper->declaration;
                }
                const auto& syntax = ast(file).decls[id.index].syntax;
                if (const auto* specifier = std::get_if<VisibilityDecl>(&syntax)) {
                    section = specifier->visibility && interner.text(*specifier->visibility) == "public";
                }
                else if (shared || std::holds_alternative<OperatorDecl>(syntax)) checkInterface({file, id}, visibility);
            }
        }

        inline void checkInterface(DeclarationRef ref, Visibility visibility, std::optional<std::size_t> declarator = {}) {
            if (visibility == Visibility::Private || index.cImports.translatedFiles.contains(ref.file)) return;
            const auto file = ref.file;
            const auto& syntax = syntaxOf(ref);
            if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                interfaceParameters(file, visibility, fn->comptimeParameters);
                writtenInterfaceType(file, visibility, fn->result);
                for (const auto& param : fn->parameters.items) parameterInterfaceType(file, visibility, param);
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&syntax)) {
                if (op->comptimeParameters) parameterPattern({file, ref.declaration.index}, *op->comptimeParameters);
                interfaceParameters(file, visibility, op->comptimeParameters);
                writtenInterfaceType(file, visibility, op->result ? op->result : op->operation.conversion);
                for (const auto& param : op->parameters.items) parameterInterfaceType(file, visibility, param);
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                    if (declarator && i != *declarator) continue;
                    const auto& item = vars->declarators[i];
                    if (item.comptimeParameters) parameterPattern({file, ref.declaration.index}, *item.comptimeParameters);
                    interfaceParameters(file, visibility, item.comptimeParameters);
                    const auto written = type(file, vars->type);
                    if (result.table.valueType(written) == inferred && item.name) {
                        if (!item.comptimeParameters) interfaceType(visibility, declarationType({file, ref.declaration, i}), item.name->at.source);
                        else checkInferredConstantInterface({file, ref.declaration, i}, item, visibility);
                    }
                    else writtenInterfaceType(file, visibility, vars->type);
                }
            }
            else if (const auto* field = std::get_if<FieldDecl>(&syntax)) {
                writtenInterfaceType(file, visibility, field->type, field->pack);
            }
            else if (const auto* field = std::get_if<FieldRequirementDecl>(&syntax)) {
                writtenInterfaceType(file, visibility, field->type);
            }
            else if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                interfaceParameters(file, visibility, alias->parameters);
                if (alias->parameters && !alias->trait) {
                    auto& definition = typeAlias(ref, *alias->parameters);
                    if (definition.parameters) {
                        const auto at = ast(file).types[alias->target.index].source;
                        interfaceType(visibility, aliasTarget(ref, *alias, definition, definition.parameters->parameters, at), at);
                    }
                }
                else if (alias->parameters) writtenInterfaceType(file, visibility, alias->target);
                else interfaceType(visibility, declarationType(ref), ast(file).types[alias->target.index].source);
            }
            else if (const auto* record = std::get_if<TypeDecl>(&syntax)) {
                interfaceParameters(file, visibility, record->parameters);
                memberInterfaces(file, visibility, record->body.members, false);
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                interfaceParameters(file, visibility, enumeration->parameters);
                writtenInterfaceType(file, visibility, enumeration->trait);
                writtenInterfaceType(file, visibility, enumeration->tagType);
                for (const auto& item : enumeration->body.variants)
                    if (const auto* variant = std::get_if<Variant>(&item)) writtenInterfaceType(file, visibility, variant->payload);
                memberInterfaces(file, visibility, enumeration->body.members, true);
            }
            else if (const auto* trait = std::get_if<TraitDecl>(&syntax)) {
                interfaceParameters(file, visibility, trait->parameters);
                memberInterfaces(file, visibility, trait->body.members, true);
            }
        }

        inline void checkInferredConstantInterface(DeclarationRef ref, const Declarator& item, Visibility visibility) {
            const auto at = item.name->at.source;
            // Infer the definition's type with symbolic comptime parameters. The
            // caller's actual arguments never participate in this interface check.
            auto diagnostic = checker().checkingTrial([&](Derived& trial) -> std::optional<Diagnostic> {
                trial.constantSlot = ref.declarator;
                const auto inferredType = trial.constantExpression(ref.file, item.initializer, fixedType(inferred));
                const auto before = trial.result.diagnostics.size();
                trial.interfaceType(visibility, inferredType, at);
                if (trial.result.diagnostics.size() == before) return {};
                return trial.result.diagnostics.back();
            });
            if (diagnostic && reportedInterfaces.insert(at).second) fail(std::move(*diagnostic));
        }

        inline void checkGenericImplementationInterface(DeclarationRef ref, ID owner) {
            if (typeVisibility(owner) == Visibility::Private) return;
            const auto& impl = std::get<TraitImplementationDecl>(syntaxOf(ref));
            if (impl.trait.empty() || !impl.trait.back().name) return;
            const auto& segment = impl.trait.back();
            const auto& uses = names.at(ref.file).uses;
            const auto use = std::ranges::find(uses, segment.name->at.source, &NameUse::range);
            if (use == uses.end()) return;
            const auto* trait = identityOf(use->target);
            if (!trait) return;
            const auto& syntax = syntaxOf(*trait);
            if (!std::holds_alternative<TraitDecl>(syntax) && !std::holds_alternative<AliasDecl>(syntax)) return;
            const auto identity = segment.arguments ? traitApplication(ref.file, *trait, *segment.arguments) : declarationType(*trait);
            checkImplementationInterface(segment, owner, identity);
        }

        inline void checkInterfaces() {
            for (const auto& [site, visibility] : index.graph.visibility)
                checkInterface({site.first, DeclID{site.second}}, visibility);
            const auto publicInterfaces = reportedInterfaces;
            for (const auto& [key, sites] : index.graph.exportSites) {
                const auto [file, declaration, declarator] = key;
                const DeclarationRef ref{file, DeclID{declaration}, declarator};
                if (index.graph.visibilityOf(ref) != Visibility::Public) continue;
                reportedInterfaces = publicInterfaces;
                const auto first = result.diagnostics.size();
                const auto blocks = index.graph.blocks.find({file, declaration});
                if (blocks != index.graph.blocks.end()) {
                    for (auto block : blocks->second) checkInterface(block, Visibility::Exported);
                }
                else checkInterface(ref, Visibility::Exported, declarator);
                const auto errors = takeInterfaceDiagnostics(first);
                reportExportInterfaces(ref, sites, errors);
            }
            reportedInterfaces = publicInterfaces;
            for (const auto& [site, members] : index.members) {
                if (!typeParameters.contains(site)) continue;
                const DeclarationRef type{site.first, DeclID{site.second}};
                const auto& syntax = syntaxOf(type);
                const auto* record = std::get_if<TypeDecl>(&syntax);
                const auto& name = record ? record->name : std::get<EnumDecl>(syntax).name;
                if (!name) continue;
                const auto owner = nominal(type, *name);
                for (auto impl : members.implementations) checkGenericImplementationInterface(impl, owner);
                if (auto found = genericImplementations.find(site); found != genericImplementations.end())
                    for (auto impl : found->second) checkGenericImplementationInterface(impl, owner);
            }
            for (const auto& [site, refs] : aliasedImplementations)
                for (const auto& impl : refs) checkGenericImplementationInterface(impl.implementation, impl.pattern.signature);
        }

        inline std::vector<Diagnostic> takeInterfaceDiagnostics(std::size_t first) {
            std::vector<Diagnostic> interfaces;
            auto at = result.diagnostics.begin() + first;
            while (at != result.diagnostics.end()) {
                if (at->code == "type.interface-visibility") {
                    interfaces.push_back(std::move(*at));
                    at = result.diagnostics.erase(at);
                }
                else ++at;
            }
            return interfaces;
        }

        inline void reportExportInterfaces(DeclarationRef ref, const std::vector<std::pair<Symbol, SourceRange>>& sites,
            const std::vector<Diagnostic>& errors) {
            for (const auto& [name, at] : sites) {
                for (auto diagnostic : errors) {
                    const auto& syntax = syntaxOf(ref);
                    const auto* vars = std::get_if<VariableDecl>(&syntax);
                    const auto original = vars && vars->declarators[ref.declarator].name
                        ? vars->declarators[ref.declarator].name->at.source : typeDeclarationSite(ref);
                    diagnostic.related.push_back({original, "Exported declaration"});
                    diagnostic.related.push_back({diagnostic.range, "Interface declared here"});
                    diagnostic.range = at;
                    fail(std::move(diagnostic));
                }
            }
        }

        inline void checkImplementationInterface(const PathSegment& segment, ID owner, ID identity) {
            const auto visibility = std::min(typeVisibility(owner), typeVisibility(identity));
            if (visibility == Visibility::Private) return;
            const auto declaration = [&](ID type) -> std::optional<DeclarationRef> {
                if (result.table[type].declaration) return declarationOf(type);
                return {};
            };
            const auto ownerRef = declaration(owner);
            const auto traitRef = declaration(identity);
            const auto writtenVisibility = [&](std::optional<DeclarationRef> ref, ID type) {
                return ref && !index.cImports.translatedFiles.contains(ref->file)
                    ? index.graph.visibilityOf(*ref) : typeVisibility(type);
            };
            const auto declaredVisibility = std::min(writtenVisibility(ownerRef, owner), writtenVisibility(traitRef, identity));
            const auto& parts = result.table[identity].parts;
            for (std::size_t i = 0; i < parts.size(); ++i) {
                auto at = segment.name->at.source;
                if (segment.arguments) {
                    const auto& arguments = segment.arguments->items;
                    at = i < arguments.size()
                        ? std::visit([](const auto& item) { return item.at.source; }, arguments[i])
                        : segment.arguments->at.source;
                }
                interfaceType(declaredVisibility, parts[i], at, "This trait implementation's interface");
                if (visibility == declaredVisibility) continue;
                const auto first = result.diagnostics.size();
                interfaceType(visibility, parts[i], at, "This trait implementation's interface");
                const auto errors = takeInterfaceDiagnostics(first);
                for (auto ref : {ownerRef, traitRef}) {
                    if (!ref || index.graph.visibilityOf(*ref) != Visibility::Public) continue;
                    const auto& sites = index.graph.exportSites;
                    if (const auto found = sites.find(index.graph.exportKey(index.graph.blockOwner(*ref))); found != sites.end())
                        reportExportInterfaces(*ref, found->second, errors);
                }
            }
        }

        inline void declaration(FileID file, DeclID id, bool body) {
            if (checker().checkpoint) checker().checkpoint();
            const auto& syntax = ast(file).decls[id.index].syntax;
            const DeclarationRef ref{file, id};
            if (const auto* exported = std::get_if<ExportDecl>(&syntax)) {
                const DeclarationRef target{file, exported->declaration};
                const auto* fn = std::get_if<FunctionDecl>(&ast(file).decls[target.declaration.index].syntax);
                if (body && exported->cLinkage && fn && fn->name) {
                    const auto sig = declarationType(target);
                    if (fn->comptimeParameters || !cCompatible(sig))
                        fail(fn->name->at.source, "type.c-export-signature", "A C export requires a non-generic C-compatible closure signature.");
                    else if (!result.cExports.emplace(fn->name->symbol, target).second)
                        fail(fn->name->at.source, "type.c-export-duplicate", "Another function exports this C symbol.");
                }
                declaration(file, exported->declaration, body);
            }
            else if (const auto* visibility = std::get_if<TopLevelVisibilityDecl>(&syntax)) declaration(file, visibility->declaration, body);
            else if (const auto* member = std::get_if<MemberDecl>(&syntax)) declaration(file, member->declaration, body);
            else if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                if (alias->parameters && !alias->trait) {
                    auto& definition = typeAlias(ref, *alias->parameters);
                    if (definition.parameters) {
                        const auto at = ast(file).decls[id.index].source;
                        const auto& parameters = definition.parameters->parameters;
                        const auto target = aliasTarget(ref, *alias, definition, parameters, at);
                        if (recordingAliasApplications && target.index > inferred.index
                            && std::ranges::all_of(alias->parameters->items, [&](const auto& parameter) {
                                return parameter.category && interner.text(*parameter.category) == "type"
                                    && !parameter.pack && !parameter.constraint;
                            })) {
                            auto& patterns = current && current->contains(at) ? current->typeAliasPatterns : result.files.at(file).typeAliasPatterns;
                            patterns.try_emplace(id.index, TypeAliasPattern{target, parameters});
                        }
                    }
                }
                else {
                    const auto actual = declarationType(ref);
                    bind(alias->name, {actual, writtenPattern(file, alias->target, actual)});
                }
            }
            else if (const auto* record = std::get_if<TypeDecl>(&syntax)) {
                bind(record->name, fixedType(declarationType(ref)));
                if (body && record->parameters) checkIndependentRuntimeCondition(ref, record->condition, record->name);
                if (body && record->name) {
                    const auto* members = membersOf(nominal(ref, *record->name));
                    if (members && members->blocks.front() == ref) {
                        if (record->parameters && !members->fieldPacks.empty()) for (auto impl : members->implementations) {
                            const auto& spec = std::get<TraitImplementationDecl>(syntaxOf(impl));
                            if (spec.trait.empty() || !spec.trait.back().name) continue;
                            const auto at = spec.trait.back().name->at.source;
                            const auto& uses = names.at(impl.file).uses;
                            const auto target = std::ranges::find_if(uses, [&](const NameUse& use) { return use.range == at && identityOf(use.target); });
                            if (target == uses.end()) continue;
                            const auto& trait = *identityOf(target->target);
                            const auto requirements = traits.find({trait.file, trait.declaration.index});
                            if (requirements == traits.end()) continue;
                            for (auto requirement : requirements->second.fields) {
                                const auto& name = std::get<FieldRequirementDecl>(syntaxOf(requirement)).name;
                                if (name && members->fieldPacks.contains(name->symbol)) {
                                    invalidPackRequirements.emplace(impl.file, impl.declaration.index, name->symbol.index);
                                    fail(at, "type.trait-field", "A field pack cannot satisfy a field requirement.");
                                }
                            }
                        }
                        for (const auto field : members->fields) {
                            const auto& decl = std::get<FieldDecl>(syntaxOf(field));
                            const auto& item = fieldBinding(field);
                            if (!item.name) continue;
                            const auto found = members->names.find(item.name->symbol);
                            if (found != members->names.end() && (decl.pack || found->second.kind == "field-pack")
                                && identityOf(found->second) && *identityOf(found->second) != field)
                                fail(item.at.source, "type.duplicate-field", "This field name is already declared.");
                            if (!decl.pack || field.declarator) continue;
                            const auto slot = members->fieldPacks.find(item.name->symbol);
                            const auto at = ast(field.file).decls[field.declaration.index].source;
                            if (!members->positional)
                                fail(at, "type.field-pack", "A field pack requires a positional type.");
                            else if (decl.fields.size() != 1 || item.initializer)
                                fail(at, "type.field-pack", "Declare one field pack without a default value.");
                            else {
                                const auto* selected = operandName(field.file, decl.type);
                                if (slot == members->fieldPacks.end() || !selected || !namesTypePack(*selected)
                                    || (record->parameters && record->parameters->items[slot->second].category
                                        && interner.text(*record->parameters->items[slot->second].category) == "trait"))
                                    fail(at, "type.field-pack", "Use a type or enum parameter pack of this type without any modifiers.");
                            }
                        }
                    }
                }
                if (!record->parameters && (!body || permittedType(declarationType(ref), record->condition ? record->condition->at.source : ast(file).decls[id.index].source)))
                    for (auto child : record->body.members) declaration(file, child, body);
                if (body && record->parameters && record->name) {
                    const auto* members = membersOf(nominal(ref, *record->name));
                    if (members && members->blocks.front() == ref) for (auto field : members->fields) {
                        if (std::get<FieldDecl>(syntaxOf(field)).pack) continue;
                        const auto init = fieldBinding(field).initializer;
                        if (!init) continue;
                        const auto element = declarationType(field);
                        if (!concreteType(element) || dependsOnParameter(ast(field.file).exprs[init->index].source))
                            checkGenericDefault(field.file, *init, element);
                        else fieldDefault(field, deferred, element);
                    }
                }
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                bind(enumeration->name, fixedType(declarationType(ref)));
                if (body && !enumeration->body.variants.empty())
                    if (const auto* section = std::get_if<FailureSection>(&enumeration->body.variants.back()))
                        fail(section->at.source, "type.enum-failure", "A failure section requires at least one failure variant.");
                if (body && enumeration->parameters) checkIndependentRuntimeCondition(ref, enumeration->condition, enumeration->name);
                if (!enumeration->parameters && (!body || permittedType(declarationType(ref), enumeration->condition ? enumeration->condition->at.source : ast(file).decls[id.index].source))) {
                    if (body) checkEnum(ref, *enumeration, declarationType(ref));
                    for (auto child : enumeration->body.members) declaration(file, child, body);
                }
            }
            else if (body && std::holds_alternative<TraitDecl>(syntax)) {
                if (const auto trait = traits.find({file, id.index}); trait != traits.end())
                    for (auto field : trait->second.fields) {
                        if (mentionsSelf(field)) continue;
                        const auto written = std::get<FieldRequirementDecl>(syntaxOf(field)).type;
                        checker().checkVoidStorage(field.file, written, type(field.file, written), "field");
                    }
            }
            else if (const auto* d = std::get_if<DestructorDecl>(&syntax); d && body && checksBody(ref)) {
                auto owner = ownerType(file, id);
                bind(d->receiver, bindingType({owner, ownerPattern(owner)}, d->mutableReceiver));
                const auto saved = std::exchange(returnType, result.table.primitive("void"));
                checker().statement(file, d->body, returnType);
                returnType = saved;
            }
            else if (const auto* impl = std::get_if<TraitImplementationDecl>(&syntax)) {
                const auto it = implementationOwners.find({file, id.index});
                if (body && impl->condition && it != implementationOwners.end()) checkImplementationCondition(ref, result.table.valueType(it->second));
                if (!impl->condition || (it != implementationOwners.end() && implementationEnabled(ref, it->second, true)))
                    for (auto child : impl->body.members)
                        if (std::holds_alternative<OperatorDecl>(ast(file).decls[child.index].syntax)) declaration(file, child, body);
            }
            else if (const auto* op = std::get_if<OperatorDecl>(&syntax); op && body) {
                const auto owner = ownerType(file, id);
                if (owner == deferred || index.files.at(file)->hasError(op->parameters.at.source)) return;
                const auto name = op->operation.spelling ? interner.text(*op->operation.spelling) : std::string_view{};
                const auto at = op->operation.nameSource();
                validateGenericIndexPair(ref, owner);
                if (name == ".." && invalidEndOperators.contains(at)) return;
                if (name != ".." && std::ranges::none_of(op->parameters.items, [](const Parameter& p) { return p.receiver; }))
                    fail(at, "type.operator-receiver", "An operator function needs a `self` receiver.");
                const auto sig = declarationType(ref);
                const auto returns = op->result ? type(file, *op->result) : deferred;
                if ((name == "++" || name == "--") && returns != result.table.primitive("void"))
                    fail(at, "type.operator-result", "Increment and decrement must return `void`.");
                if ((name == "==" || name == "<" || name == ">") && returns != result.table.primitive("bool"))
                    fail(at, "type.operator-result", "A comparison operator must return `bool`.");
                if (
                    name == "if"
                    && op->result
                    && !std::holds_alternative<BuiltinType>(ast(file).types[op->result->index].syntax)
                    && returns != deferred
                    && returns != error
                    && returns != result.table.primitive("bool")
                )
                    fail(at, "type.condition-result", "`op if` must return `bool`.");
                if (sig == deferred || sig == error) return;
                const auto& parts = result.table[sig].parts;
                result.operatorSignatures[{file, id.index}] = sig;
                validateIndex(ref, owner, sig);
                if (
                    op->parameters.items.size() == 2
                    && op->parameters.items.back().receiver
                    && parts[1] == owner
                    && !implementationOwners.contains({file, id.index})
                ) {
                    if (const auto left = ownOperator(owner, name, 2, 0)) {
                        const auto& other = result.table[declarationType(*left)].parts;
                        if (other.size() == 3 && result.table.accepts(other[2], owner, false))
                            result.diagnostics.push_back({"type.unused-right-operator", "The left form is always chosen for these operand types.", at, {}, DiagnosticSeverity::Warning});
                    }
                }
                if (op->body && checksBody(ref)) checker().callableBody(file, *op, parts);
            }
            else if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                const auto callable = declarationType(ref);
                bind(fn->name, fixedType(callable));
                const bool entryPoint = fn->name && interner.text(fn->name->symbol) == "main" && !ast(file).module && !owners.contains({file, id.index});
                if (body && entryPoint) {
                    if (fn->comptimeParameters) fail(fn->comptimeParameters->at.source, "type.entry-parameters", "The entry point cannot have compile-time parameters.");
                    const auto returns = type(file, fn->result);
                    const auto at = ast(file).types[fn->result.index].source;
                    if (
                        returns != error
                        && returns != deferred
                        && returns != inferred
                        && result.table[returns].name != "i32"
                        && !std::ranges::any_of(names.at(file).diagnostics, [&](const Diagnostic& d) { return d.code == "resolve.entry-result" && d.range.begin == at.begin; })
                    )
                        fail(at, "type.entry-result", "The entry point must return `i32`.");
                }
                if (body && type(file, fn->result) == inferred) {
                    const auto at = ast(file).types[fn->result.index].source;
                    if (invalidCallableTypes.insert(at).second) fail(at, "type.return-type", "Write the return type of a named function.");
                }
                if (body && fn->body && (fn->comptimeParameters || runtimePacks(fn->parameters))) {
                    const auto returns = type(file, fn->result);
                    if (result.table[returns].form == TypeForm::Iterator && hasSourceYield(ast(file), *fn->body))
                        generatorParameters(fn->parameters, fn->contracts);
                }
                if (body && fn->comptimeParameters && !index.cImports.external(ref))
                    checkIndependentRuntimeCondition(ref, fn->condition, fn->name);
                if (index.cImports.external(ref) || !body || fn->comptimeParameters || runtimePacks(fn->parameters)) return;
                if (!permits(ref, fn->condition, fn->name, {}, {}, {}, fn->condition ? fn->condition->at.source : ast(file).decls[id.index].source)) {
                    if (fn->body) markBranch(ast(file).stmts[fn->body->index].source, false);
                    return;
                }
                if (checksBody(ref)) checker().functionBody(file, *fn, callable, entryPoint);
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                    const auto& item = vars->declarators[i];
                    if (item.comptimeParameters) {
                        if (body) {
                            if (writtenMutableType(file, vars->type))
                                fail(item.at.source, "type.constant-mutable", "A parametric constant must be immutable.");
                            const auto& expr = ast(file).exprs[item.initializer.index];
                            if (
                                const auto* binary = std::get_if<BinaryExpr>(&expr.syntax);
                                binary
                                && (interner.text(binary->operation) == "|" || interner.text(binary->operation) == "&")
                                && (namesType(file, binary->left) || namesType(file, binary->right))
                            )
                                fail(expr.source, "type.trait-operand", "The trait expression needs grouping for the `in` query.", "Enclose the trait expression in parentheses.");
                            if (checker().invalidAtConstantDefinition(file, vars->type, item.initializer))
                                invalidConstantInitializer(file, item.initializer);
                        }
                        continue;
                    }
                    auto declaredType = declarationType({file, id, i});
                    if (invalidAutoTypes.contains({file, vars->type.index})) {
                        bind(item.name, fixedType(error));
                        continue;
                    }
                    // declarationType already checked the initializer of an inferred binding.
                    const bool deduced = current && body && result.table.valueType(type(file, vars->type)) == inferred;
                    const auto pattern = deduced ? expressionPattern(file, item.initializer) : writtenPattern(file, vars->type, declaredType);
                    bind(item.name, bindingType({declaredType, pattern}, writtenMutableType(file, vars->type)));
                    if (body) rememberStorageBinding(item.name, deduced ? TypeOrExpr{item.initializer} : TypeOrExpr{vars->type});
                    if (deduced && item.name && (!local.variantOnlyExpressions.empty() || !local.variantOnlyBindings.empty())) {
                        const auto at = item.name->at.source;
                        auto& variantOnly = scope(at).variantOnlyBindings;
                        if (expressionPattern(file, item.initializer, PatternUse::RedundantCast) != pattern)
                            variantOnly.emplace(at.file, at.begin);
                        else variantOnly.erase({at.file, at.begin});
                    }
                    if (index.cImports.external(ref)) continue;
                    if (body && !checker().initializeGlobal({file, id, i}, *vars, {declaredType, pattern})) continue;
                    if (body && declaredType != error) {
                        const auto initial = this->record(file, item.initializer).type;
                        if (declaredType == deferred && initial.index > inferred.index)
                            checker().requireType(file, vars->type, declaredType, RequiredOperation::Binding);
                        else checker().requireExpression(file, item.initializer, initial);
                    }
                    if (body && item.name && result.table[declaredType].form != TypeForm::Mutable) {
                        const auto value = knownValue(file, item.initializer, declaredType);
                        if (value != deferred && !needsRelocation(value)) rememberBindingConstant(item.name->at.source, value);
                    }
                }
            }
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) {
                if (fields->pack) return;
                for (std::size_t i = 0; i < fields->fields.size(); ++i) {
                    const auto& field = fields->fields[i];
                    auto fieldType = declarationType(ref);
                    bind(field.name, fixedType(fieldType));
                    if (body) checker().requireType(file, fields->type, fieldType, RequiredOperation::Binding, fieldType == error);
                    if (body && result.table.inferredArray(fieldType)) fail(field.at.source, "type.array-length", "A field needs a fixed array length.");
                    if (body && result.table[fieldType].form == TypeForm::Mutable) fail(field.at.source, "type.field-mutability", "A field takes its mutability from its containing place.");
                    if (body && field.initializer) fieldDefault({file, id, i}, deferred, fieldType);
                }
            }
        }
    };
} // namespace AOO::Frontend