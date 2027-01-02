#pragma once

#include "BranchMembers.hpp"
#include "DocumentSyntax.hpp"
#include "ImplicitHints.hpp"
#include "NavigationIndex.hpp"
#include "ReflectionHovers.hpp"

namespace AOO::LSP {
    struct NavigationBuilder : private NavigationIndex {
        using NavigationIndex::NavigationIndex;

        inline void hints(std::vector<Navigation::InlayHint>& output) {
            ImplicitHints{details}.build(output);
        }

        struct RefactorSite {
            Frontend::SourceRange at;
            std::set<Frontend::SourceRange> targets;
            std::optional<Frontend::SourceRange> left;
            bool capture = false;
        };

        inline const Entry* writtenPackMember(const Frontend::NameUse& use) const {
            const auto* id = std::get_if<Frontend::ExprID>(&use.node);
            if (!id || !use.name) return nullptr;
            const auto* access = std::get_if<Frontend::MemberExpr>(&ast.exprs[id->index].syntax);
            if (!access || access->dereference) return nullptr;
            const auto* index = std::get_if<Frontend::IndexExpr>(&ast.exprs[access->operand.index].syntax);
            if (!index || index->slice) return nullptr;
            const auto* base = declarations.primary(ast.file, index->operand);
            if (!base || base->target.kind != "pack") return nullptr;
            const auto* entry = declarations.find(base->target);
            if (!entry || !entry->type) return nullptr;
            const auto* field = declaredMember(entry->name.file, *entry->type, *use.name, {}, true);
            return field && field->kind == Kind::Property ? field : nullptr;
        }

        inline std::vector<RefactorSite> refactorSites() {
            std::vector<RefactorSite> sites;
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& syntax = ast.exprs[i].syntax;
                if (const auto* initializer = std::get_if<Frontend::InitializerExpr>(&syntax)) {
                    const Frontend::ExprID id{i};
                    const auto& table = session.types.table;
                    const auto& type = table[table.valueType(expressions[i].type)];
                    for (const auto& item : initializer->items) {
                        if (!item.field) continue;
                        const auto* entry = type.declaration ? member(*type.declaration, item.field->symbol) : nullptr;
                        if (!entry) entry = contextualMember(id, item.field->symbol);
                        if (!entry || entry->kind != Kind::Property) continue;
                        const auto at = item.field->at.source;
                        std::optional<Frontend::SourceRange> value;
                        if (const auto use = names.shorthandFields.find(at.begin); use != names.shorthandFields.end())
                            if (const auto* binding = declarations.find(names.uses[use->second].target)) value = binding->name;
                        if (value) sites.push_back({at, {*value}, entry->name});
                        else sites.push_back({at, {entry->name}});
                    }
                }
                if (const auto* lambda = std::get_if<Frontend::LambdaExpr>(&syntax))
                    for (const auto& capture : lambda->captures.items) {
                        if (!capture.name || capture.initializer) continue;
                        const auto at = capture.name->at.source;
                        if (auto use = std::ranges::find(names.uses, at, &Frontend::NameUse::range); use != names.uses.end())
                            if (const auto* binding = declarations.find(use->target); binding && binding->name != at)
                                sites.push_back({at, {binding->name}, at, true});
                    }
            }
            for (const auto& node : ast.stmts) {
                const auto* unpack = std::get_if<Frontend::DestructuringStmt>(&node.syntax);
                if (!unpack || unpack->positional) continue;
                const auto value = unpack->initializer;
                for (const auto& slot : unpack->bindings) {
                    const auto [local, field] = unpack->names(slot);
                    if (!field) continue;
                    const auto at = field->at.source;
                    std::set<Frontend::SourceRange> targets;
                    const auto add = [&](const Entry* entry) {
                        if (entry && entry->kind == Kind::Property) targets.insert(entry->name);
                    };
                    const auto collect = [&](const Frontend::TypeTable& table, Frontend::SemanticTypeID id) {
                        const auto& type = table[table.valueType(id)];
                        if (type.declaration) add(member(*type.declaration, field->symbol));
                    };
                    collect(session.types.table, expressions[value.index].type);
                    for (const auto& [instance, expression] : details.instances[value.index])
                        collect(session.types.table, expression->type);
                    if (const auto* definition = details.definitionFacts[value.index])
                        collect(session.genericDefinitions->types.table, definition->type);
                    if (targets.empty()) add(receiverMember(value, field->symbol));
                    if (!targets.empty()) sites.push_back({at, std::move(targets), local == field ? std::optional{at} : std::nullopt});
                }
            }
            return sites;
        }

        inline std::vector<Frontend::SourceRange> typeDefinitions(std::size_t offset, const Navigation& navigation) const {
            std::vector<Frontend::SourceRange> sites;
            const auto add = [&](const Frontend::TypeTable& table, Frontend::SemanticTypeID id) {
                while (id > Frontend::TypeTable::inferred) {
                    const auto& type = table[id];
                    if (type.form == Frontend::TypeForm::Nominal && type.declaration) {
                        const auto owner = session.graph.blockOwner({type.declaration->first, Frontend::DeclID{type.declaration->second}});
                        if (const auto* entry = declarations.find(owner); entry && std::ranges::none_of(sites, [&](auto site) { return site == entry->name; }))
                            sites.push_back(entry->name);
                        break;
                    }
                    if (type.parts.empty() || (type.form != Frontend::TypeForm::Mutable && type.form != Frontend::TypeForm::Pointer
                        && type.form != Frontend::TypeForm::Nullable && type.form != Frontend::TypeForm::Slice
                        && type.form != Frontend::TypeForm::Array)) break;
                    id = type.parts.front();
                }
            };
            const auto binding = [&](Frontend::SourceRange site) {
                if (const auto file = session.types.files.find(site.file); file != session.types.files.end())
                    for (const auto& declared : file->second.declarations)
                        if (declared.site == site) add(session.types.table, declared.type);
                if (site.file == ast.file) {
                    if (const auto found = bindings.find(site.begin); found != bindings.end()) add(session.types.table, found->second);
                    if (session.genericDefinitions)
                        for (auto instance : session.genericDefinitions->bodies)
                            for (const auto& declared : session.genericDefinitions->types.instances[instance].declarations)
                                if (declared.site == site) add(session.genericDefinitions->types.table, declared.type);
                }
            };
            for (const auto* groups : {&navigation.referenceSites, &navigation.referenceBindings}) {
                const auto at = groups->upper_bound(offset);
                if (at != groups->begin()) {
                    const auto& site = std::prev(at)->second;
                    if (offset <= site.range.end) for (const auto target : site.targets) binding(target);
                }
            }
            if (!sites.empty()) return sites;
            // Prefer the innermost expression at the caret with a known type.
            for (std::size_t length = 0, i = 0; i < ast.exprs.size(); ++i) {
                const auto& span = ast.exprs[i].source;
                if (offset < span.begin || offset >= span.end || (length && span.end - span.begin >= length)) continue;
                std::vector<Frontend::SourceRange> outer;
                outer.swap(sites);
                add(session.types.table, expressions[i].type);
                if (const auto* definition = details.definitionFacts[i]) add(session.genericDefinitions->types.table, definition->type);
                for (const auto& [instance, expression] : details.instances[i]) add(session.types.table, expression->type);
                if (sites.empty()) sites.swap(outer);
                else length = span.end - span.begin;
            }
            return sites;
        }

        // Unopened inputs contribute references without building editor hovers.
        template<class Interested, class Record>
        static inline void patternReferences(const Declarations& declarations, SourceLocations& locations,
            const Boot::AnalysisSession::Syntax& syntax, unsigned pointerBits, Interested interested, Record record) {
            const auto file = syntax.source.id();
            const auto& ast = declarations.session.index->files.at(file)->ast;
            std::vector<const Frontend::NameUse*> uses;
            shortPatterns(ast, [&](auto callee, auto, auto) {
                const auto* use = declarations.primary(file, callee);
                if (use && use->name && interested(*use)) uses.push_back(use);
            });
            if (uses.empty()) return;
            if (!locations.uris.contains(file)) locations.location(uses.front()->range);
            NavigationBuilder builder(declarations, locations, syntax, false, pointerBits);
            builder.types();
            builder.branchMembers.build();
            for (const auto* use : uses) {
                const auto selection = builder.patternSelection(*use);
                if (!selection.refined) continue;
                if (selection.observed) {
                    for (const auto& [caller, ref] : selection.observed->instances)
                        record(use->range, declarations.find(ref, true));
                }
                else if (selection.branch.hits.empty()) record(use->range, selection.variant);
                else for (const auto& hit : selection.branch.hits) record(use->range, hit.entry);
            }
        }

        inline Navigation build(const Navigation& resolved, const Frontend::CompilationTarget* target = nullptr) {
            result.folds = resolved.folds;
            types();
            branchMembers.build();
            std::map<std::size_t, Frontend::SourceRange> declarationOperatorHovers;
            for (std::size_t i = 0; i < ast.decls.size(); ++i) {
                if (const auto* op = std::get_if<Frontend::OperatorDecl>(&ast.decls[i].syntax)) {
                    if (const auto* entry = declarations.find(Frontend::DeclarationRef{ast.file, Frontend::DeclID{i}})) {
                        const auto name = entry->name;
                        const Frontend::SourceRange keyword{name.file, name.begin, name.begin + 2};
                        declarationOperatorHovers.emplace(name.begin, operatorHover(op->operation, keyword));
                    }
                }
            }
            for (auto it = declarations.sites.lower_bound({ast.file, 0}); it != declarations.sites.end() && it->first.first == ast.file; ++it) {
                const auto& entry = it->second;
                const auto hoverAt = declarationOperatorHovers.find(entry.name.begin);
                insert(entry.name, entry, bindings[entry.name.begin], true, {}, {},
                    hoverAt == declarationOperatorHovers.end() ? std::nullopt : std::optional{hoverAt->second});
                if (entry.kind == Kind::Method || entry.kind == Kind::Property)
                    referenceTarget(entry.name, entry.name);
            }
            const auto& importHovers = declarations.importHovers;
            for (auto it = importHovers.lower_bound({ast.file, 0}); it != importHovers.end() && it->first.first == ast.file; ++it)
                hover.visibleBindings.emplace(it->first.second, it->second);
            const auto& scope = session.graph.files.at(ast.file);
            aliases(scope.imports, scope.importSites);
            aliases(scope.names, scope.nameSites);
            for (const auto& use : names.uses) reference(use);
            if (target) TargetCondition::visit(document, *target, {}, [&](const TargetCondition& condition) {
                for (const auto& use : condition.resolved.uses) {
                    compilerHover(use, condition.ast, condition.names, condition.types);
                    std::optional<Frontend::DeclarationRef> ref;
                    if (const auto* id = std::get_if<Frontend::ExprID>(&use.node)) {
                        const auto& names = condition.resolved.expressions[id->index];
                        if (!names.empty() && &condition.resolved.uses[names.back()] == &use)
                            ref = condition.types.files.at(condition.ast.file).expressions[id->index].target;
                    }
                    if (!ref && use.target.kind == "variant" && use.target.identity)
                        if (const auto* selected = std::get_if<Frontend::DeclarationRef>(&*use.target.identity)) ref = *selected;
                    if (ref) if (const auto variant = condition.variant(*ref))
                        builtin(use.range, Kind::EnumMember, targetVariantSignature(variant->first, variant->second));
                }
            });
            // A local binding normally uses spelling-based highlighting. Its
            // same-spelled variant must be excluded once the pattern wins.
            if (!shadowedPatternBindings.empty())
                for (const auto& [offset, site] : result.referenceBindings)
                    for (const auto target : site.targets)
                        if (shadowedPatternBindings.contains(target)) referenceTarget(site.range, target);
            details.sourceOperandTypes.resize(ast.exprs.size());
            // Initializers and arguments may point at names later in the file.
            for (const auto& [at, entry, type, ref] : pending) {
                const auto* display = entry;
                if (ref) {
                    const auto& call = expressions[ref->index];
                    if (const auto* requirement = packedTraitHover(call.requirement.ref, entry)) display = requirement;
                }
                auto context = details.describe(*display, ref);
                if (ref && context.relatedAlias && conditionalTraitMembers.contains(ref->index)
                    && !hover.definitionAlias(*context.relatedAlias)) context.relatedAlias.reset();
                if (ref) result.hovers.try_emplace(at.begin, hover.describe(at, *display, type, expressions[ref->index].calls, context));
                else result.hovers.try_emplace(at.begin, hover.describe(at, *display, type, {}, context));
            }
            const auto highlightRoles = documentHighlightRoles();
            DocumentSyntax{document, result, highlightRoles, names}.build();
            keywords();
            for (const auto& node : ast.stmts)
                if (const auto* unpack = std::get_if<Frontend::DestructuringStmt>(&node.syntax)) destructuring(*unpack);
            for (std::size_t i = 0; i < expressions.size(); ++i) {
                const auto& syntax = ast.exprs[i].syntax;
                if (const auto* match = std::get_if<Frontend::MatchExpr>(&syntax)) patternBindings(match->body);
                if (const auto* unwrap = std::get_if<Frontend::UnwrapExpr>(&syntax); unwrap && unwrap->handler.match)
                    patternBindings(*unwrap->handler.match);
                const auto& checked = expressions[i];
                if (auto type = hover.spelling(checked.type); !type.empty() && !details.narrowedMembers.contains(i)) {
                    // Only the final name denotes the value of a path or member.
                    const auto id = Frontend::ExprID{i};
                    const auto& value = ast.exprs[id.index].syntax;
                    if (std::holds_alternative<Frontend::PathExpr>(value) || std::holds_alternative<Frontend::MemberExpr>(value)) {
                        const auto* use = declarations.primary(ast.file, id);
                        if (use && use->name && use->target.status != Frontend::NameStatus::Error && !result.items.contains(use->range.begin))
                            result.hovers.try_emplace(use->range.begin, Navigation::Hover{use->range, type});
                    }
                }
                operation(i);
            }
            reflections();
            syntaxColors();
            details.build();
            for (const auto& group : operatorHoverGroups) {
                const auto first = result.hovers.find(group.front().begin);
                if (first == result.hovers.end()) continue;
                for (std::size_t i = 1; i < group.size(); ++i) {
                    auto value = first->second;
                    value.range = group[i];
                    result.hovers.insert_or_assign(value.range.begin, std::move(value));
                }
            }
            return std::move(result);
        }

    private:
        BranchMembers branchMembers{declarations, ast};
        ReflectionHovers reflectionDisplay{details};
        std::set<Frontend::SourceRange> shadowedPatternBindings;
        std::set<std::size_t> conditionalTraitMembers;

        inline void candidateMembers(Frontend::SourceRange at, const std::vector<BranchMembers::Hit>& hits, Kind fallback) {
            if (hits.empty()) return;
            ObservedHover value;
            std::set<Frontend::SourceRange> sites;
            for (const auto& [entry, condition] : hits) {
                const bool modified = entry->runtime && !entry->runtime->items.empty() && entry->runtime->items.front().mutableReceiver;
                value.classify(hover.documentation(entry->documentation.value_or(entry->name)), entry->kind, false, modified);
                if (condition) {
                    auto row = std::pair{hover.signature(*entry, {}), branchMembers.describe(*condition)};
                    if (std::ranges::find(value.rows.writtenCases, row) == value.rows.writtenCases.end())
                        value.rows.writtenCases.push_back(std::move(row));
                }
                if (session.sources.file(entry->name.file).path() != "<literal-code>" || locations.primary.starts_with("untitled:"))
                    sites.insert(entry->name);
                referenceTarget(at, entry->name, entry->topLevel);
            }
            if (sites.size() == 1) addItem(at, *declarations.find(*sites.begin()));
            else if (!sites.empty()) addDefinitionSites(at, value.sharedKind ? *value.kind : fallback, sites);
            observedHover(at, value);
        }

        inline bool branchMember(Frontend::ExprID id, Frontend::SourceRange at, Frontend::Symbol name,
                                 const Frontend::MemberExpr* access, const Frontend::PathExpr* path) {
            auto match = access ? branchMembers.access(*access, name, at, {details.initializers, details.conditionalBindings}) :
                path ? branchMembers.path(*path, name, at) : BranchMembers::Match{};
            if (!match.narrowed && !match.constrained) return false;
            if (match.narrowed) details.narrowedMembers.try_emplace(id.index, std::move(match.owners));
            if (match.disagree) {
                if (!details.instances[id.index].empty()) observedMember(at, id, access);
                else candidateMembers(at, match.hits, Kind::Property);
                return true;
            }
            expressions[id.index].resolved = match.entry;
            if (match.entry) {
                if (access) referenceTarget(at, match.entry->name);
                if (match.constrained && !match.writtenOnly) conditionalTraitMembers.insert(id.index);
                insert(at, *match.entry, {}, false, {}, match.writtenOnly ? std::nullopt : std::optional{id});
            }
            else if (access) result.referenceSites.try_emplace(at.begin, Navigation::ReferenceSite{at, {}});
            return true;
        }

        inline void reflectionItemHover(Frontend::SourceRange at, std::span<const Frontend::ReflectionFact> facts,
                                        const ReflectionHovers::Path* path = nullptr, const Frontend::HandleItem* knownHandleItem = nullptr,
                                        std::string owner = {}) {
            using enum Frontend::ReflectionKind;
            const auto& fact = facts.front();
            Kind kind = Kind::Property;
            if (fact.kind == Type) kind = Kind::Type;
            else if (fact.kind == Trait) kind = Kind::Interface;
            else if (fact.kind == Function) kind = Kind::Function;
            const auto* item = fact.space ? Frontend::reflectionItem(*fact.space, fact.item) : nullptr;
            const auto* handleItem = fact.selection ? Frontend::reflectionHandleItem(fact.selection->kind, fact.item) : knownHandleItem;
            const auto meaning = item ? item->meaning : handleItem ? handleItem->meaning : std::string_view{"The number of elements in the pack."};
            const auto written = declarations.text(path ? path->range : at);
            const auto base = path ? declarations.text(source(path->base)) : std::string{};
            if (owner.empty() && path) {
                if (const auto subject = reflectionDisplay.subjectOf(path->base)) {
                    owner = declarations.text(source(*subject));
                    if (fact.kind == Function) if (const auto* use = declarations.primary(ast.file, *subject)) {
                        if (const auto* entry = declarations.find(use->target); entry && entry->type && entry->kind != Kind::TypeParameter) {
                            const auto& tree = session.index->files.at(entry->name.file)->ast;
                            owner = declarations.text(tree.types[entry->type->index].source);
                        }
                    }
                }
                else if (fact.item == "tag") if (const auto origin = reflectionOrigin(path->base); origin && origin->kind == Frontend::HandleKind::Variant)
                    owner = enumReflectionSubject(origin->pack);
            }
            result.hovers.insert_or_assign(at.begin, Navigation::Hover{at,
                reflectionDisplay.item(at, written, base, std::move(owner), facts, path, handleItem), std::string(meaning)});
            result.highlights.insert_or_assign(at.begin, Navigation::Highlight{at, kind});
        }

        inline std::string unknownHandle(Frontend::SourceRange at, Frontend::SourceRange pack,
                                         std::optional<Frontend::SourceRange> binding) const {
            if (binding) return "auto " + declarations.text(*binding) + " in " + declarations.text(pack);
            Frontend::SourceRange written{at.file, std::min(at.begin, pack.begin), std::max(at.end, pack.end)};
            const auto label = std::ranges::lower_bound(result.tokens, written.end, {}, &Frontend::SourceRange::begin);
            if (label != result.tokens.end() && label->begin == written.end && label->kind == Frontend::TokenKind::Label)
                written.end = label->end;
            return "auto " + declarations.text(written);
        }

        inline void reflectionHandleHover(Frontend::SourceRange at, const std::vector<Frontend::ReflectionFact>& facts) {
            using enum Frontend::HandleKind;
            const auto first = std::ranges::find_if(facts, [](const auto& fact) {
                return fact.selection && fact.owner.index > Frontend::TypeTable::inferred.index;
            });
            const auto& fact = first == facts.end() ? facts.front() : *first;
            const auto& selected = *fact.selection;
            const auto type = hover.spelling(selected.memberType);
            const auto kindName = Frontend::handleKindName(selected.kind);
            const bool varying = first == facts.end() || std::ranges::any_of(facts, [&](const auto& choice) {
                return choice.selection && choice.owner.index > Frontend::TypeTable::inferred.index
                    && (choice.owner != fact.owner || *choice.selection != selected);
            });
            std::string display, docs;
            Kind kind = Kind::Constant;
            if (varying && selected.origin) {
                display = unknownHandle(at, *selected.origin, selected.binding);
            } else if (!varying) {
                if (selected.kind == Field || selected.kind == Variant) {
                    kind = selected.kind == Field ? Kind::Property : Kind::EnumMember;
                    auto name = hover.spelling(fact.owner);
                    if (selected.name) name += ":" + std::string(session.names.text(*selected.name));
                    else name += "[" + std::to_string(selected.ordinal) + "]";
                    if (selected.kind == Field) display = "(field) " + type + " " + name;
                    else display = "(variant) " + name + (type.empty() || type == "void" ? "" : "(" + type + ")");
                } else if (selected.kind == Argument && selected.argument) {
                    display = reflectionDisplay.argumentHandle(fact);
                } else {
                    display = "(" + std::string(kindName) + ") " + (selected.voidContract ? "~" : "") + type;
                }
            }
            if (selected.binding) {
                referenceTarget(at, *selected.binding);
                result.items.insert_or_assign(at.begin, Navigation::Item{at, Kind::Constant, *selected.binding});
            } else if (!varying && selected.member && selected.name) {
                if (const auto* entry = expressionTarget(*selected.member)) {
                    result.items.erase(at.begin);
                    addItem(at, *entry);
                    referenceTarget(at, entry->name);
                    docs = hover.documentation(entry->documentation.value_or(entry->name));
                }
            }
            if (!display.empty()) {
                result.hovers.insert_or_assign(at.begin, Navigation::Hover{at, std::move(display), std::move(docs)});
                result.highlights.insert_or_assign(at.begin, Navigation::Highlight{at, kind, false, false, selected.binding == at});
            }
        }

        struct ReflectionOrigin {
            Frontend::HandleKind kind;
            Frontend::SourceRange selection;
            Frontend::SourceRange pack;
            std::optional<Frontend::SourceRange> binding{};
        };

        inline std::optional<ReflectionOrigin> reflectionOrigin(Frontend::TypeOrExpr operand) const {
            using namespace Frontend;
            const auto indexed = [&](TypeOrExpr base, SourceRange at) -> std::optional<ReflectionOrigin> {
                const auto* name = declarations.primary(ast.file, base);
                if (!name || !name->target.reflection || name->expansion) return {};
                const auto kind = reflectionPackKind(name->target.reflection->name);
                if (!kind) return {};
                auto pack = std::visit([&](auto id) {
                    if constexpr (std::is_same_v<decltype(id), ExprID>) return ast.exprs[id.index].source;
                    else return ast.types[id.index].source;
                }, base);
                if (pack.end >= at.end) return {};
                at.begin = pack.end;
                return ReflectionOrigin{*kind, at, pack};
            };
            if (const auto* id = std::get_if<ExprID>(&operand)) {
                const auto& node = ast.exprs[id->index];
                if (const auto* index = std::get_if<IndexExpr>(&node.syntax); index && !index->slice)
                    return indexed(index->operand, node.source);
                if (const auto* group = std::get_if<GroupExpr>(&node.syntax)) {
                    const auto inner = reflectionOrigin(group->expression);
                    return inner && inner->kind != HandleKind::Variant ? inner : std::nullopt;
                }
                if (const auto* type = std::get_if<TypeOperandExpr>(&node.syntax)) return reflectionOrigin(type->type);
            } else {
                const auto& node = ast.types[std::get<TypeID>(operand).index];
                if (const auto* array = std::get_if<ArrayType>(&node.syntax); array && array->length)
                    return indexed(array->element, node.source);
                if (const auto* group = std::get_if<GroupType>(&node.syntax)) return reflectionOrigin(group->type);
            }
            const auto* name = declarations.primary(ast.file, operand);
            if (!name) return {};
            if (name->target.binding && name->target.binding->file == ast.file) {
                const auto found = names.reflectionBindings.find(name->target.binding->begin);
                if (found != names.reflectionBindings.end())
                    return ReflectionOrigin{found->second.kind, name->range, found->second.pack, found->second.binding};
            }
            if (name->target.reflection && name->expansion)
                if (const auto kind = reflectionPackKind(name->target.reflection->name))
                    return ReflectionOrigin{*kind, name->range, source(operand)};
            return {};
        }

        inline std::string enumReflectionSubject(Frontend::SourceRange pack) const {
            const auto qualifier = details.token(pack.begin, pack.end, "enum");
            if (!qualifier) return {};
            const auto it = std::ranges::lower_bound(result.tokens, qualifier->begin, {}, &Frontend::SourceRange::begin);
            if (it == result.tokens.begin() || declarations.text(*std::prev(it)) != ":") return {};
            const auto subject = declarations.text({pack.file, pack.begin, std::prev(it)->begin});
            return llvm::StringRef(subject).rtrim().str();
        }

        inline void packLengthHover(const ReflectionHovers::Path& path, Frontend::SourceRange at) {
            using namespace Frontend;
            const auto* base = declarations.primary(ast.file, path.base);
            if (!base || base->expansion || base->target.status == NameStatus::Error) return;
            const auto* member = std::get_if<ExprID>(&path.base);
            const auto* entry = member ? details.resolved[member->index] : nullptr;
            const bool pack = base->target.kind == "pack" || base->target.kind == "reflection-pack" || base->target.kind == "field-pack"
                || (entry && entry->fieldPack);
            HoverBuilder::Results lines;
            const auto written = declarations.text(path.range);
            if (const auto* id = std::get_if<ExprID>(&path.node)) {
                const auto* definition = details.definitionFacts[id->index];
                if (definition && definition->builtin == "pack-length" && definition->constantBits)
                    lines.add(written, std::to_string(*definition->constantBits), nullptr);
                else details.each(*id, [&](ExpressionHovers::Instance instance, const TypedExpression& value) {
                    if (value.builtin == "pack-length" && value.constantBits)
                        lines.add(written, std::to_string(*value.constantBits), instance);
                });
            }
            if (!pack && lines.groups.empty()) return;
            const bool missing = lines.groups.empty();
            if (missing && base->target.kind == "pack") {
                // Declaration conditions need not leave a typed expression.
                // Their instances still own the actual pack arguments.
                for (const auto& instance : session.types.instances) {
                    if (!instance.contains(path.range)) continue;
                    if (const auto length = reflectionDisplay.parameterPackLength(path.base, *base, &instance))
                        lines.add(written, std::to_string(*length), &instance);
                }
            }
            auto code = "usize " + written;
            if (auto values = hover.format(lines); !values.empty()) code += "\n" + values;
            if (missing) result.highlights.try_emplace(at.begin, Navigation::Highlight{at, Kind::Property});
            result.hovers.insert_or_assign(at.begin, Navigation::Hover{at, std::move(code), "The number of elements in the pack."});
        }

        inline void reflections() {
            using namespace Frontend;
            const auto found = session.types.reflections.find(ast.file);
            const auto typed = [&](SourceRange at) {
                return found != session.types.reflections.end() && found->second.contains(at);
            };
            const auto fallback = [&](const ReflectionOrigin& origin) {
                const auto at = origin.selection;
                if (typed(at)) return;
                if (origin.binding) {
                    referenceTarget(at, *origin.binding);
                    result.items.insert_or_assign(at.begin, Navigation::Item{at, Kind::Constant, *origin.binding});
                }
                result.hovers.insert_or_assign(at.begin, Navigation::Hover{at, unknownHandle(at, origin.pack, origin.binding)});
                result.highlights.insert_or_assign(at.begin, Navigation::Highlight{at, Kind::Constant, false, false, origin.binding == at});
            };
            for (const auto& [begin, binding] : names.reflectionBindings)
                fallback({binding.kind, binding.binding, binding.pack, binding.binding});
            for (const auto& use : names.uses) {
                const auto* item = use.target.reflection;
                if (!item || typed(use.range)) continue;
                const auto path = reflectionDisplay.path(use);
                const ReflectionFact fact{item->space, item->name, item->kind};
                reflectionItemHover(use.range, {&fact, 1}, path ? &*path : nullptr);
            }
            std::map<SourceRange, ReflectionHovers::Path> paths;
            const auto path = [&](const auto* node, TypeOrExpr id) {
                if (!node || !node->segment.name) return;
                const auto at = node->segment.name->at.source;
                const auto word = session.names.text(node->segment.name->symbol);
                const auto written = reflectionDisplay.path(id, at);
                if (!written) return;
                if (typed(at)) { paths.insert_or_assign(at, *written); return; }
                if (const auto origin = reflectionOrigin(node->base)) {
                    if (const auto* item = reflectionHandleItem(origin->kind, word)) {
                        const ReflectionFact fact{.item = word, .kind = item->kind};
                        reflectionItemHover(at, {&fact, 1}, &*written, item,
                            origin->kind == HandleKind::Variant ? enumReflectionSubject(origin->pack) : std::string{});
                    }
                }
                else if (word == "len" && !node->segment.arguments) packLengthHover(*written, at);
            };
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                if (const auto origin = reflectionOrigin(ExprID{i})) fallback(*origin);
                path(std::get_if<PathExpr>(&ast.exprs[i].syntax), ExprID{i});
            }
            for (std::size_t i = 0; i < ast.types.size(); ++i) {
                if (const auto origin = reflectionOrigin(TypeID{i})) fallback(*origin);
                path(std::get_if<PathType>(&ast.types[i].syntax), TypeID{i});
            }
            if (found != session.types.reflections.end()) for (const auto& [at, facts] : found->second) {
                if (facts.front().item.empty()) reflectionHandleHover(at, facts);
                else {
                    const auto written = paths.find(at);
                    reflectionItemHover(at, facts, written == paths.end() ? nullptr : &written->second);
                }
            }
        }

        inline void patternBindings(const Frontend::MatchBody& body) {
            for (const auto& arm : body.arms) {
                const Frontend::SpelledName* binding = nullptr;
                for (const auto id : arm.patterns) {
                    const auto* operand = std::get_if<Frontend::OperandPattern>(&ast.patterns[id.index].syntax);
                    if (!operand) continue;
                    const auto* call = std::get_if<Frontend::CallExpr>(&ast.exprs[operand->expression.index].syntax);
                    // The resolver binds the first payload for the entire arm.
                    // Later alternatives spell that same binding again.
                    if (!call || call->arguments.items.size() != 1) continue;
                    const auto& arg = call->arguments.items.front();
                    if (!arg.value || arg.name || arg.expansion) continue;
                    const auto* payload = std::get_if<Frontend::NameExpr>(&ast.exprs[arg.value->index].syntax);
                    if (!payload || !payload->name || payload->arguments) continue;
                    const auto& name = *payload->name;
                    if (id == arm.patterns.front()) binding = &name;
                    if (!binding || binding->symbol != name.symbol) continue;
                    const auto site = binding->at.source;
                    const Entry variable{site, Kind::Constant, declarations.text(site)};
                    insert(name.at.source, variable, bindings[site.begin], binding == &name);
                }
            }
        }

        struct PatternSelection {
            const Entry* variant = nullptr;
            bool refined = false;
            BranchMembers::Match branch{};
            const ShortPattern* observed = nullptr;
        };

        inline PatternSelection patternSelection(const Frontend::NameUse& use) {
            const auto* id = std::get_if<Frontend::ExprID>(&use.node);
            if (!id || !use.name) return {};
            const auto it = shortPatternNames.find(id->index);
            if (it == shortPatternNames.end() || declarations.primary(ast.file, *id) != &use) return {};
            const auto& pattern = it->second;
            const auto subject = details.origin(pattern.subject);
            const Entry* variant = nullptr;
            if (pattern.checked.ref) variant = declarations.find(*pattern.checked.ref, true);
            if (!variant && pattern.defined.ref) variant = declarations.find(*pattern.defined.ref, true);
            if (!variant) {
                auto branch = branchMembers.pattern(pattern.subject, *use.name, use.range, {details.initializers, details.conditionalBindings});
                if (pattern.checked.ambiguous && branch.disagree && !pattern.instances.empty())
                    return {.refined = true, .observed = &pattern};
                if (!pattern.checked.ambiguous && !pattern.defined.ambiguous) {
                    if (branch.entry || branch.disagree) return {branch.entry, true, std::move(branch)};
                    const auto* written = receiverMember(subject, *use.name);
                    if (written && written->kind == Kind::EnumMember) variant = written;
                }
            }
            if (variant) return {variant, true};
            const auto knownNonVariant = [&](const Frontend::TypeTable& table, Frontend::SemanticTypeID type) {
                const auto& shape = table[table.valueType(type)];
                if (shape.form == Frontend::TypeForm::Primitive || shape.form == Frontend::TypeForm::Literal) return true;
                if (shape.form != Frontend::TypeForm::Nominal || !shape.declaration) return false;
                const auto owner = session.index->members.find(*shape.declaration);
                if (owner == session.index->members.end() || !owner->second.completeBody) return false;
                const auto name = owner->second.names.find(*use.name);
                return name == owner->second.names.end() || name->second.kind != "variant";
            };
            if (knownNonVariant(session.types.table, expressions[subject.index].type)) return {};
            if (const auto* definition = details.definitionFacts[subject.index];
                definition && knownNonVariant(session.genericDefinitions->types.table, definition->type)) return {};
            const auto* lexical = declarations.find(use.target);
            if (!lexical) return {};
            switch (lexical->kind) {
                case Kind::Interface: case Kind::Struct: case Kind::Enum: case Kind::Type: case Kind::TypeParameter:
                case Kind::Namespace: case Kind::Function: case Kind::Method: return {nullptr, true};
                default: return {};
            }
        }

        inline bool patternReference(const Frontend::NameUse& use) {
            auto [variant, refined, branch, selected] = patternSelection(use);
            if (!refined) return false;
            if (variant) {
                const auto id = std::get<Frontend::ExprID>(use.node);
                auto& checked = expressions[id.index];
                checked.resolved = details.resolved[id.index] = variant;
                if (!branch.owners.empty()) details.narrowedMembers.try_emplace(id.index, std::move(branch.owners));
                insert(use.range, *variant, checked.type, false, {}, branch.writtenOnly ? std::nullopt : std::optional{id});
            } else if (selected) {
                ObservedHover value;
                for (const auto& [caller, ref] : selected->instances) {
                    if (const auto* entry = declarations.find(ref, true)) {
                        value.add(caller, hover.signature(*entry, {}), hover.documentation(entry->documentation.value_or(entry->name)),
                                  entry->kind, ref);
                        referenceTarget(use.range, entry->name);
                    }
                }
                observed(use.range, value, Kind::EnumMember);
            } else if (!branch.hits.empty()) candidateMembers(use.range, branch.hits, Kind::EnumMember);
            else result.referenceSites.try_emplace(use.range.begin, Navigation::ReferenceSite{use.range, {}});
            if (const auto* lexical = declarations.find(use.target); lexical && lexical != variant
                && !lexical->topLevel && !lexical->implementationParameter)
                shadowedPatternBindings.insert(lexical->name);
            result.refinedPatternNames.insert(use.range.begin);
            return true;
        }

        inline const Entry* argument(const Frontend::NameUse& use) {
            const Entry* owner = nullptr;
            bool runtime = false;
            if (const auto* id = std::get_if<Frontend::ExprID>(&use.node)) {
                const auto* call = std::get_if<Frontend::CallExpr>(&ast.exprs[id->index].syntax);
                runtime = call != nullptr;
                const auto& callee = expressions[call ? details.ungroup(call->callee).index : id->index];
                // An implementation may rename the parameters of its trait.
                if (callee.requirement.ambiguous) return nullptr;
                owner = callee.requirement.ref ? declarations.find(*callee.requirement.ref) : callee.resolved;
                if (!owner && expressions[id->index].target.ref) owner = declarations.find(*expressions[id->index].target.ref);
            }
            else if (const auto* id = std::get_if<Frontend::TypeID>(&use.node)) {
                if (const auto* name = declarations.primary(ast.file, *id)) owner = declarations.find(name->target);
            }
            if (!owner) return nullptr;
            auto find = [&](const auto* list) -> const Entry* {
                if (list)
                    for (const auto& param : list->items)
                        if (param.name && param.name->symbol == use.name) {
                            if (runtime) hover.namedParameters.emplace(use.range.begin, param.at.source);
                            return declarations.find(param.name->at.source);
                        }
                return nullptr;
            };
            return runtime ? find(owner->runtime) : find(owner->comptime);
        }

        inline void destructuring(const Frontend::DestructuringStmt& unpack) {
            const auto type = expressions[unpack.initializer.index].type;
            const auto& shape = session.types.table[session.types.table.valueType(type)];
            for (const auto& slot : unpack.bindings) {
                const auto [local, field] = unpack.names(slot);
                if (!field || field == local) continue;
                const auto* entry = shape.declaration ?
                    member(*shape.declaration, field->symbol) :
                    receiverMember(unpack.initializer, field->symbol);
                if (entry) insert(field->at.source, *entry, bindings[local->at.source.begin]);
            }
        }

        inline void compilerHover(const Frontend::NameUse& use, const Frontend::AST& tree,
            const Frontend::Interner& names, const Frontend::ProgramTypes& types) {
            using namespace Frontend;
            if (!use.name) return;
            auto root = names.text(*use.name);
            std::string_view member;
            const auto prefix = [&](const auto* path) -> std::string_view {
                if (!path || !path->segment.name || path->segment.name->at.source != use.range) return {};
                if (const auto* expr = std::get_if<ExprID>(&path->base)) {
                    if (const auto* name = std::get_if<NameExpr>(&tree.exprs[expr->index].syntax); name && name->compiler && name->name)
                        return names.text(name->name->symbol);
                } else {
                    const auto base = std::get<TypeID>(path->base);
                    if (const auto* name = std::get_if<NamedType>(&tree.types[base.index].syntax); name && name->name)
                        return names.text(name->name->symbol);
                }
                return {};
            };
            if (!root.starts_with('#')) {
                member = root;
                if (const auto* expr = std::get_if<ExprID>(&use.node)) root = prefix(std::get_if<PathExpr>(&tree.exprs[expr->index].syntax));
                else if (const auto* type = std::get_if<TypeID>(&use.node)) root = prefix(std::get_if<PathType>(&tree.types[type->index].syntax));
                if (!root.starts_with('#')) return;
            }
            const auto* item = compilerIdentifier(root, member);
            const bool module = member.empty() && compilerModule(root);
            if (!item && !module) return;
            auto written = std::string(root);
            std::string code;
            using enum CompilerIdentifierForm;
            auto kind = Kind::Macro;
            if (!member.empty()) {
                written += ':' + std::string(member);
                kind = item->form == Type ? Kind::Enum : item->form == Value ? Kind::Constant : Kind::Function;
            }
            result.highlights.try_emplace(use.range.begin, Navigation::Highlight{use.range, kind, false, false, false, member.empty()});
            if (module) code = "module " + written;
            else if (item->form == Type) code = "enum " + written;
            else {
                code = std::string(item->produces) + " " + written;
                using enum CompilerArguments;
                switch (item->arguments) {
                    case Expression: code += "(expr)"; break;
                    case OptionName: code += "(name)"; break;
                    case Message: code += "(pieces...)"; break;
                    case ConditionAndMessage: code += "(condition, pieces...)"; break;
                    case None: break;
                }
                if (item->form == Value && use.target.identity) {
                    if (const auto* ref = std::get_if<DeclarationRef>(&*use.target.identity)) {
                        const auto found = types.globalConstants.find({ref->file, ref->declaration.index, ref->declarator});
                        const auto& constants = types.table.constantNames;
                        if (constants && found != types.globalConstants.end()) {
                            const auto& value = types.table[found->second];
                            if (value.variant) if (const auto variant = constants->variants.find(*value.variant); variant != constants->variants.end())
                                code += "\n" + written + " = " + variant->second;
                        }
                    }
                }
            }
            result.hovers.try_emplace(use.range.begin, Navigation::Hover{use.range, std::move(code),
                item ? std::string(item->meaning) : std::string{}});
        }

        inline void reference(const Frontend::NameUse& use) {
            auto at = use.range;
            const auto& target = use.target;
            if (at.begin >= at.end || target.kind == "literal") return;
            if (patternReference(use) || target.status == Frontend::NameStatus::Error) return;
            if (const auto self = declarations.implicitTraitSelf(use)) {
                if (addItem(at, *self)) {
                    result.highlights.emplace(at.begin, Navigation::Highlight{at, Kind::Self});
                    result.hovers.emplace(at.begin, Navigation::Hover{at, self->signature});
                }
                return;
            }
            compilerHover(use, ast, session.names, session.types);
            if (target.kind == "current-module") {
                const auto* entry = declarations.find(target);
                const auto label = entry ? entry->signature : "module <root>";
                result.highlights.try_emplace(at.begin, Navigation::Highlight{at, Kind::Keyword});
                result.hovers.try_emplace(at.begin, Navigation::Hover{at, label, {}});
                return;
            }
            std::optional<Frontend::SourceRange> operatorPrefix;
            std::optional<Frontend::SourceRange> operatorKeyword;
            if (target.kind == "operator") {
                const auto token = std::ranges::lower_bound(result.tokens, at.begin, {}, &Frontend::SourceRange::begin);
                if (token != result.tokens.begin()) {
                    const auto& prefix = *std::prev(token);
                    if (declarations.text(prefix) == "op") {
                        operatorKeyword = prefix;
                        const auto gap = result.source.bytes().substr(prefix.end, at.begin - prefix.end);
                        if (gap.find_first_not_of(" \t") == std::string_view::npos) at.begin = prefix.begin;
                        else operatorPrefix = prefix;
                    }
                }
            }
            if (target.binding) {
                const auto site = *target.binding;
                const auto binding = declarations.importSites.find({site.file, site.begin});
                if (binding != declarations.importSites.end()) hover.visibleBindings.try_emplace(at.begin, binding->second);
                else if (target.status == Frontend::NameStatus::Import)
                    hover.visibleBindings.try_emplace(at.begin, HoverBuilder::Binding{declarations.text(at)});
            }
            const auto* entry = declarations.find(target);
            if (entry) if (const auto* id = std::get_if<Frontend::ExprID>(&use.node)) {
                if (const auto* lambda = std::get_if<Frontend::LambdaExpr>(&ast.exprs[id->index].syntax);
                    lambda && std::ranges::any_of(lambda->captures.items, [&](const auto& capture) {
                        return !capture.initializer && capture.name && capture.name->at.source.begin == at.begin;
                    })) {
                    if (auto item = result.items.find(at.begin); item != result.items.end())
                        item->second.definition = locations.location(entry->name, true);
                    return;
                }
            }
            Frontend::SemanticTypeID type;
            if (target.kind == "named-argument") entry = argument(use);
            else if (const auto* id = std::get_if<Frontend::ExprID>(&use.node)) {
                auto& expr = expressions[id->index];
                const auto& syntax = ast.exprs[id->index].syntax;
                if (!entry && target.kind == "field" && use.name && std::holds_alternative<Frontend::InitializerExpr>(syntax)) {
                    if (const auto* definition = details.definitionFacts[id->index]) {
                        const auto& table = session.genericDefinitions->types.table;
                        const auto& shape = table[table.valueType(definition->type)];
                        if (shape.declaration) entry = member(*shape.declaration, *use.name);
                    }
                    const auto& shape = session.types.table[session.types.table.valueType(expr.type)];
                    if (!entry && shape.declaration) entry = member(*shape.declaration, *use.name);
                    if (!entry) if (const auto* field = contextualMember(*id, *use.name); field && field->kind == Kind::Property) entry = field;
                }
                else if (declarations.primary(ast.file, *id) == &use) {
                    type = expr.type;
                    const auto* access = std::get_if<Frontend::MemberExpr>(&syntax);
                    const auto* path = std::get_if<Frontend::PathExpr>(&syntax);
                    // Publish the branch member first. Keep the ordinary type
                    // context for other hovers, including inferred locals.
                    const bool narrowed = use.name && branchMember(*id, at, *use.name, access, path);
                    if (access && use.name) {
                        if (expr.definitionTarget.ref) entry = expressionTarget(*expr.definitionTarget.ref);
                        if (!entry && details.instances[id->index].empty() && expr.target.ref
                            && std::holds_alternative<Frontend::TraitQueryExpr>(ast.exprs[details.ungroup(access->operand).index].syntax))
                            entry = expressionTarget(*expr.target.ref);
                        if (!entry && !expr.definitionTarget.ambiguous && !expr.definitionError)
                            entry = receiverMember(access->operand, *use.name);
                    }
                    if (!entry && path) {
                        if (expr.definitionTarget.ref) entry = expressionTarget(*expr.definitionTarget.ref);
                        if (const auto* requirement = declaredTraitPath(*path); requirement && use.name) {
                            const auto call = details.calls.find(id->index);
                            if (call != details.calls.end() && !call->second->arguments.items.empty()) {
                                const auto receiver = call->second->arguments.items.front().value;
                                if (receiver && receiverMember(*receiver, *use.name) == requirement) entry = requirement;
                            }
                        }
                    }
                    if (!entry && target.status == Frontend::NameStatus::None && expr.definitionTarget.ref
                        && std::holds_alternative<Frontend::NameExpr>(syntax))
                        entry = declarations.find(*expr.definitionTarget.ref, true);
                    const auto* selected = expr.target.ref ? expressionTarget(*expr.target.ref) : nullptr;
                    if (!entry && !expr.definitionError && (access || path)
                        && !(selected && packedTraitHover(expr.requirement.ref, selected)) && observedMember(at, *id, access, !narrowed)) {
                        details.instanceMembers.insert(id->index);
                        return;
                    }
                    if (!entry && expr.target.ref && !(access && expr.definitionError)) {
                        entry = expressionTarget(*expr.target.ref);
                        if (access && use.name && entry && !details.instances[id->index].empty() && receiverMember(details.origin(access->operand), *use.name) != entry)
                            details.instanceMembers.insert(id->index);
                    }
                    if (!entry && target.status == Frontend::NameStatus::None && use.name && !expr.target.ambiguous
                        && !expr.definitionTarget.ambiguous && std::holds_alternative<Frontend::NameExpr>(syntax)) {
                        if (const auto* variant = contextualMember(*id, *use.name); variant && variant->kind == Kind::EnumMember) entry = variant;
                    }
                    if (!entry && (expr.builtin == "fromBits" || expr.builtin == "toBits" || expr.builtin == "inf" || expr.builtin == "nan")) {
                        if (narrowed) return;
                        const bool method = expr.builtin == "fromBits" || expr.builtin == "toBits";
                        const auto& parts = session.types.table[type].parts;
                        if (method && !parts.empty()) {
                            const auto owner = expr.builtin == "fromBits" ? hover.spelling(parts.front()) :
                                session.types.table[parts.front()].name == "u32" ? "f32" : "f64";
                            const auto signature = hover.spelling(parts.front()) + " " + owner + ":" + std::string(expr.builtin)
                                + (expr.builtin == "fromBits" ? "(" + hover.spelling(parts.back()) + " bits)" : "(self)");
                            builtin(at, Kind::Method, signature);
                        }
                        else if (!method) builtin(at, Kind::Property, hover.spelling(type) + " " + hover.spelling(type) + ":" + std::string(expr.builtin));
                        return;
                    }
                    if (!entry && use.name && access) {
                        const auto& trait = session.types.table[expr.trait];
                        if (trait.declaration) entry = member(*trait.declaration, *use.name, true);
                        if (!entry && !expr.builtin.empty()) {
                            if (narrowed) return;
                            const auto kind = expr.builtin == "ptr" || expr.builtin == "len" ? Kind::Method : Kind::Property;
                            builtin(at, kind, hover.spelling(type));
                            return;
                        }
                    }
                    if (!entry && !expr.target.ambiguous && path) {
                        entry = declaredTraitPath(*path);
                        if (const auto* base = std::get_if<Frontend::ExprID>(&path->base); !entry && use.name && base) entry = receiverMember(*base, *use.name);
                    }
                    details.resolved[id->index] = entry;
                    if (narrowed) return;
                    expr.resolved = entry;
                    if (access) {
                        if (entry) referenceTarget(at, entry->name);
                        else result.referenceSites.try_emplace(at.begin, Navigation::ReferenceSite{at, {}});
                    }
                }
            }
            if (entry) {
                if (entry->typeAlias) {
                    std::optional<HoverBuilder::AliasApplication> alias;
                    if (const auto* expr = std::get_if<Frontend::ExprID>(&use.node)) alias = hover.aliasApplication(ast.file, *expr);
                    else if (const auto* type = std::get_if<Frontend::TypeID>(&use.node)) alias = hover.aliasApplication(ast.file, *type);
                    if (alias && alias->name == at) hover.aliasUses.try_emplace(at.begin, std::move(*alias));
                }
                if (operatorPrefix) addItem(*operatorPrefix, *entry);
                if (MemoryLayouts::typeName(entry->kind))
                    if (const auto* written = std::get_if<Frontend::TypeID>(&use.node))
                        if (const auto* ids = hover.layouts.at(ast.types[written->index].source); ids && ids->size() == 1)
                            type = *ids->begin();
                if (type == Frontend::TypeTable::deferred && entry->name.file == ast.file) type = bindings[entry->name.begin];
                const auto* expr = std::get_if<Frontend::ExprID>(&use.node);
                std::optional<Frontend::SourceRange> hoverAt;
                if (operatorKeyword && entry->kind == Kind::Operator) {
                    if (expr) {
                        if (const auto* path = std::get_if<Frontend::PathExpr>(&ast.exprs[expr->index].syntax); path && path->segment.operation)
                            hoverAt = operatorHover(*path->segment.operation, *operatorKeyword);
                    }
                    else if (const auto* id = std::get_if<Frontend::TypeID>(&use.node)) {
                        if (const auto* path = std::get_if<Frontend::PathType>(&ast.types[id->index].syntax); path && path->segment.operation)
                            hoverAt = operatorHover(*path->segment.operation, *operatorKeyword);
                    }
                }
                if (expr && entry->kind == Kind::Operator) {
                    const auto* path = std::get_if<Frontend::PathExpr>(&ast.exprs[expr->index].syntax);
                    if (path && path->segment.operation && path->segment.operation->spelling) {
                        const auto op = session.names.text(*path->segment.operation->spelling);
                        if (op == "==" || op == "<" || op == ">") {
                            referenceTarget(at, entry->name);
                            if (operatorPrefix) referenceTarget(*operatorPrefix, entry->name);
                        }
                    }
                }
                if (expr && declarations.primary(ast.file, *expr) == &use)
                    insert(at, *entry, type, false, {}, *expr, hoverAt);
                else insert(at, *entry, type, false, {}, {}, hoverAt);
            }
            else if (target.status == Frontend::NameStatus::Builtin && target.kind == "type") {
                auto spelling = declarations.text(at);
                auto documentation = hover.builtinTypeWithLayout(spelling);
                builtin(at, Kind::Type, std::move(spelling), std::move(documentation));
            }
            else if (target.kind == "compiler") builtin(at, Kind::Macro, declarations.text(at));
            else if (target.identity) {
                if (const auto* keyword = std::get_if<Frontend::CKeywordType>(&*target.identity))
                    cType(at, *keyword);
            }
        }

        static inline void append(Navigation::Hover& value, const Navigation::Hover& part) {
            if (part.code.empty()) return;
            auto appendLines = [](std::string& text, const std::string& lines) {
                if (lines.empty() || text == lines) return;
                if (!text.empty()) text += '\n';
                text += lines;
            };
            appendLines(value.code, part.code);
            appendLines(value.details, part.details);
            if (!part.documentation.empty() && value.documentation != part.documentation) {
                if (!value.documentation.empty()) value.documentation += "\n\n";
                value.documentation += part.documentation;
            }
        }

        inline Navigation::Hover condition(Frontend::SourceRange at, Frontend::ExprID operand) {
            const auto& expr = expressions[operand.index];
            if (expr.condition.ref) {
                if (const auto* entry = declarations.find(*expr.condition.ref))
                    return hover.describe(at, *entry, expr.type, expr.conditionCalls, details.receiverContext(*entry, operand));
            }
            if (expr.condition.ambiguous) return {at};
            const auto declared = details.sourceOperandType(operand);
            auto shape = ExpressionHovers::ungroupType(declared);
            if (!shape.ends_with('?')) {
                if (auto expanded = details.expandedAlias(operand); !expanded.empty())
                    shape = ExpressionHovers::ungroupType(std::move(expanded));
            }
            auto builtin = [&](const std::string& name) -> Navigation::Hover {
                return {at, "bool " + name + ":op if(self)", "Built-in operator."};
            };
            if (!declared.empty() && (shape == "bool" || shape.ends_with('?'))) {
                bool compatible = true;
                details.each(operand, [&](ExpressionHovers::Instance, const Frontend::TypedExpression& value) {
                    const auto& type = session.types.table[value.type];
                    if (value.type != Frontend::TypeTable::deferred && (value.condition || (type.name != "bool" && type.form != Frontend::TypeForm::Nullable)))
                        compatible = false;
                });
                if (compatible) return builtin(declared);
            }
            const auto& type = session.types.table[expr.type];
            if (type.name == "bool" || type.form == Frontend::TypeForm::Nullable || type.form == Frontend::TypeForm::TraitImplementation) {
                if (auto name = hover.spelling(expr.type); !name.empty()) return builtin(name);
            }
            return {at};
        }

        // Implicit calls keep the syntax color and hover of the keyword or
        // compound operator that invokes them.
        inline const Entry* packedTraitHover(std::optional<Frontend::DeclarationRef> requirement, const Entry* implementation) const {
            if (!requirement) return nullptr;
            const auto* entry = declarations.find(*requirement);
            const auto packed = [](const Entry* callable) {
                return callable && callable->runtime && std::ranges::any_of(callable->runtime->items, &Frontend::Parameter::pack);
            };
            return packed(entry) || packed(implementation) ? entry : nullptr;
        }

        inline void operatorUse(Frontend::SourceRange at, const Target& target) {
            addDefinitions(at, Kind::Operator, target);
        }

        inline Navigation::Hover iterationHover(Frontend::SourceRange at, Frontend::ExprID operand, const IterationFact& fact, bool loop, bool discard, bool symbolic) {
            if (fact.pack) return {at, "in", "Expands the parameter pack and runs the loop body once for each element."};
            const auto& table = symbolic ? session.genericDefinitions->types.table : session.types.table;
            const auto spell = [&](Frontend::SemanticTypeID type) { return symbolic ? details.symbolicArgument(type) : hover.spelling(type); };
            const auto owner = table.valueType(fact.operand->type);
            const auto& shape = table[owner];
            if (const auto* entry = fact.operand->iterationOperator ? expressionTarget(*fact.operand->iterationOperator) : nullptr) {
                auto context = details.receiverContext(*entry, operand);
                if (entry->owner && shape.declaration) {
                    const auto [file, decl] = *shape.declaration;
                    const auto& node = session.index->files.at(file)->ast.decls[decl].syntax;
                    const auto* type = std::get_if<Frontend::TypeDecl>(&node);
                    if (type && type->parameters && &*type->parameters == entry->owner && shape.parts.size() == entry->owner->items.size()) {
                        for (std::size_t i = 0; i < entry->owner->items.size(); ++i) {
                            const auto& param = entry->owner->items[i];
                            if (!param.name) continue;
                            auto name = declarations.text(param.name->at.source);
                            if (std::ranges::none_of(context.supplied, [&](const auto& item) { return item.first == name; }))
                                context.supplied.emplace_back(std::move(name), param.pack && !symbolic ? hover.argumentSpelling(shape.parts[i]) : spell(shape.parts[i]));
                        }
                    }
                }
                return hover.describe(at, *entry, {}, {}, context);
            }
            const auto input = spell(owner);
            if (input.empty()) return {at};
            if (shape.form == Frontend::TypeForm::Iterator)
                return {at, "in " + input + " → " + input, !loop ? "Returns the iterator itself."
                    : discard ? "Resumes the iterator and discards each yielded value."
                    : "Resumes the iterator and binds each yielded value to the loop variable."};
            const bool slice = shape.form == Frontend::TypeForm::Slice;
            if (!slice && shape.form != Frontend::TypeForm::Array && shape.form != Frontend::TypeForm::Range && shape.form != Frontend::TypeForm::InclusiveRange) return {at};
            const auto& iterator = table[fact.iterator];
            if (iterator.form != Frontend::TypeForm::Iterator) return {at};
            const auto output = spell(fact.iterator);
            if (output.empty()) return {at};
            const auto& yielded = table[iterator.parts.front()];
            // A slice can yield mutable pointers through its ordinary read-only receiver.
            const bool mut = !slice && yielded.form == Frontend::TypeForm::Pointer && table[yielded.parts.front()].form == Frontend::TypeForm::Mutable;
            const bool valueReceiver = slice || shape.form == Frontend::TypeForm::Range || shape.form == Frontend::TypeForm::InclusiveRange;
            const auto receiver = valueReceiver ? "~self" : mut ? "self!" : "self";
            return {at, output + " " + input + (mut ? ":op in!(" : ":op in(") + receiver + ")", "Built-in operator."};
        }

        inline void iterationKeyword(std::size_t begin, Frontend::ExprID operand, bool loop = false, bool discard = false) {
            const auto token = details.token(begin, ast.exprs[operand.index].source.begin, "in");
            if (!token) return;
            if (const auto found = iterations.find(operand.index); found != iterations.end()) {
                const auto& facts = found->second;
                const auto fixed = [&](const std::optional<IterationFact>& fact, bool symbolic) {
                    if (!fact) return false;
                    auto value = iterationHover(*token, operand, *fact, loop, discard, symbolic);
                    if (value.code.empty()) return false;
                    if (fact->operand && fact->operand->iterationOperator) {
                        Target target;
                        target.record(fact->operand->iterationOperator);
                        operatorUse(*token, target);
                    }
                    result.hovers.try_emplace(token->begin, std::move(value));
                    return true;
                };
                if (fixed(facts.file, false) || fixed(facts.declared, true)) return;
                ObservedHover candidates;
                const bool independent = details.independentOperand(operand);
                for (const auto& [instance, fact] : facts.instances) {
                    auto value = iterationHover(*token, operand, fact, loop, discard, false);
                    if (value.code.empty()) continue;
                    const auto target = fact.operand ? fact.operand->iterationOperator : std::nullopt;
                    const auto context = independent ? nullptr : instance;
                    candidates.add(context, std::move(value.code), std::move(value.documentation), Kind::Keyword, target);
                    if (!value.details.empty()) candidates.rows.add({}, std::move(value.details), context);
                }
                // Keep grammatical coloring and document highlights independent of the resolved operator.
                operatorUse(*token, candidates.targets);
                auto display = hover.format(candidates.rows);
                if (!display.empty()) {
                    result.hovers.try_emplace(token->begin, Navigation::Hover{*token, std::move(display), candidates.docs.value_or("")});
                    return;
                }
            }
            const auto* name = declarations.primary(ast.file, details.ungroup(operand));
            if (loop && name && name->target.kind == "pack" && !name->expansion)
                result.hovers.try_emplace(token->begin, Navigation::Hover{*token, {}, "Expands the parameter pack and runs the loop body once for each element."});
        }

        inline void conditionKeyword(Frontend::SourceRange source, Frontend::ExprID operand, std::string_view keyword = "if") {
            auto token = details.token(source.begin, ast.exprs[operand.index].source.begin, keyword);
            if (!token) return;
            if (std::holds_alternative<Frontend::TraitQueryExpr>(ast.exprs[details.ungroup(operand).index].syntax)) {
                const auto test = declarations.text(ast.exprs[operand.index].source);
                result.hovers.try_emplace(token->begin,
                    Navigation::Hover{*token, std::string(keyword) + " " + test, "Tests whether the type implements the trait."});
                return;
            }
            if (const auto* symbolic = details.definitionFacts[operand.index]; symbolic && symbolic->condition) {
                if (const auto* entry = expressionTarget(*symbolic->condition)) {
                    addItem(*token, *entry);
                    result.hovers.try_emplace(token->begin, hover.describe(*token, *entry, {}, {}, details.receiverContext(*entry, operand)));
                    return;
                }
            }
            const auto declared = details.sourceOperandType(operand);
            if (!details.instances[operand.index].empty() && declared != "bool" && !declared.ends_with('?')) {
                ObservedHover candidates;
                const bool independent = details.independentOperand(operand);
                for (const auto& [instance, value] : details.instances[operand.index]) {
                    if (value->type.index <= Frontend::TypeTable::inferred.index) continue;
                    const auto context = independent ? nullptr : instance;
                    if (const auto* entry = value->condition ? expressionTarget(*value->condition) : nullptr) {
                        candidates.add(context, entry->signature, hover.documentation(entry->documentation.value_or(entry->name)), Kind::Keyword, value->condition);
                    }
                    else {
                        const auto& shape = session.types.table[value->type];
                        if (shape.name != "bool" && shape.form != Frontend::TypeForm::Nullable && shape.form != Frontend::TypeForm::TraitImplementation) continue;
                        auto type = hover.spelling(value->type);
                        if (!type.empty()) candidates.add(context, "bool " + type + ":op if(self)", "Built-in operator.", Kind::Keyword);
                    }
                }
                if (candidates.kind) {
                    operatorUse(*token, candidates.targets);
                    result.hovers.try_emplace(token->begin,
                        Navigation::Hover{*token, hover.format(candidates.rows), candidates.docs.value_or("")});
                    return;
                }
            }
            operatorUse(*token, expressions[operand.index].condition);
            auto value = condition(*token, operand);
            if (!value.code.empty()) result.hovers.try_emplace(token->begin, std::move(value));
        }

        inline void keywords() {
            for (const auto& token : result.tokens) {
                if (token.kind != Frontend::TokenKind::Keyword) continue;
                const auto word = declarations.text(token);
                if (word == "public" || word == "private") {
                    result.highlights.try_emplace(token.begin, Navigation::Highlight{token, Kind::Visibility});
                    result.hovers.try_emplace(token.begin, Navigation::Hover{token, std::string(word), {}});
                }
            }
            for (const auto& node : ast.stmts) {
                if (const auto* branch = std::get_if<Frontend::IfStmt>(&node.syntax); branch && !branch->head.type)
                    conditionKeyword(node.source, branch->head.condition);
                if (const auto* loop = std::get_if<Frontend::ForStmt>(&node.syntax); loop && loop->head) {
                    if (const auto* head = std::get_if<Frontend::CStyleFor>(&*loop->head)) conditionKeyword(node.source, head->condition, "for");
                    if (const auto* head = std::get_if<Frontend::ConditionHead>(&*loop->head); head && !head->type)
                        conditionKeyword(node.source, head->condition, "for");
                    if (const auto* head = std::get_if<Frontend::IteratorFor>(&*loop->head))
                        iterationKeyword(head->name ? head->name->at.source.end : head->at.source.begin, head->iterable, true, !head->name);
                }
            }
            for (const auto& node : ast.decls) {
                std::visit([&](const auto& decl) {
                    if constexpr (requires { decl.condition; })
                        if (decl.condition) conditionKeyword(decl.condition->at.source, decl.condition->expression);
                },
                    node.syntax);
                if (const auto* impl = std::get_if<Frontend::TraitImplementationDecl>(&node.syntax)) {
                    auto token = details.token(node.source.begin, impl->body.at.source.begin, "trait");
                    if (!token) continue;
                    auto signature = declarations.text({ast.file, token->begin, impl->body.at.source.begin});
                    result.hovers.emplace(token->begin, Navigation::Hover{*token, llvm::StringRef(signature).rtrim().str(), hover.documentation(node.source)});
                }
            }
        }

        inline bool sourceNumeric(Frontend::ExprID operand, const std::string& type) {
            if (Frontend::TypeTable::width(type)) return true;
            operand = details.origin(operand);
            const auto* entry = details.resolved[operand.index];
            if (!entry || !entry->type) return false;
            const auto file = entry->name.file;
            const auto& tree = session.index->files.at(file)->ast;
            Frontend::TypeOrExpr id = *entry->type;
            while (const auto* typeID = std::get_if<Frontend::TypeID>(&id)) {
                const auto& syntax = tree.types[typeID->index].syntax;
                if (const auto* group = std::get_if<Frontend::GroupType>(&syntax)) id = group->type;
                else if (const auto* qual = std::get_if<Frontend::QualifierType>(&syntax); qual && session.names.text(qual->qualifier) == "!")
                    id = qual->type;
                else break;
            }
            const auto* use = declarations.primary(file, id);
            const auto* parameter = use ? declarations.find(use->target) : nullptr;
            return parameter && parameter->kind == Kind::TypeParameter;
        }

        static inline std::string typeLine(std::string_view type) {
            if (type.find_first_of("\r\n") == std::string_view::npos) return std::string(type);
            std::string text;
            for (llvm::StringRef parts(type); !parts.empty();) {
                const auto [line, rest] = parts.split('\n');
                if (const auto trimmed = line.trim(); !trimmed.empty()) {
                    if (!text.empty()) text += ' ';
                    text += trimmed.str();
                }
                parts = rest;
            }
            return text;
        }

        inline void prefixOperation(Frontend::ExprID id, Frontend::SourceRange at, const Frontend::PrefixExpr& prefix, std::string_view op) {
            const auto& table = session.types.table;
            const auto operand = prefix.operand;
            const bool mutableAddress = op == "&" && details.mutableMarker(operand);
            auto description = op == "&" ? mutableAddress ? "Takes the address of the place with mutable access." :
                "Takes the address of the place." : op == "*" ? "Accesses the place pointed to by the pointer." :
                op == "+" ? "Returns the operand unchanged." : "Destroys the value of the place immediately.";
            auto signature = [&](std::string owner, const std::string& returns) {
                if (owner.empty() || returns.empty()) return std::string{};
                if (op == "&") owner = ExpressionHovers::suffixBase(std::move(owner));
                return std::string(op) + typeLine(owner) + (mutableAddress ? "!" : "") + " → " + typeLine(returns);
            };
            auto owner = details.sourceOperandType(operand);
            auto returns = op == "~" ? std::string("void") : details.prefixType(prefix, owner);
            bool checked = false;
            bool valid = false;
            HoverBuilder::Results concrete;
            details.each(id, [&](ExpressionHovers::Instance instance, const Frontend::TypedExpression& value) {
                if (value.type == Frontend::TypeTable::deferred) return;
                checked = true;
                if (value.type == Frontend::TypeTable::error || value.target || table[value.type].name == "^") return;
                if (op == "~" && table[value.type].name != "void") return;
                valid = true;
                if (owner.empty() || returns.empty()) {
                    const auto raw = op == "+" ? value.type : details.checked(operand, instance).type;
                    concrete.add({}, signature(owner.empty() ? hover.spelling(raw) : owner, hover.spelling(value.type)), instance);
                }
            });
            if (checked && !valid) return;
            if (!checked) {
                if (op == "~" && potentialVoidMarkers.contains(id.index)) return;
                if ((op == "&" || op == "~") && !details.writtenPlace(operand)) return;
                if (op == "+" && !sourceNumeric(operand, owner)) return;
            }
            auto code = signature(std::move(owner), returns);
            if (code.empty()) code = hover.format(concrete);
            if (!code.empty()) result.prefixHovers.emplace(at.begin, Navigation::Hover{at, std::move(code), description});
        }

        // A source type describes a built-in operand only when its instances
        // agree that no conversion was needed. Result types can be different,
        // for example for comparisons, condition tests and pointer subtraction.
        inline void symbolicOperand(Frontend::ExprID operation, Frontend::ExprID operand, std::string& input, std::string* output = nullptr) {
            bool usable = false, unchanged = true, sameResult = true;
            if (details.instances[operation.index].empty()) return;
            details.each(operation, [&](ExpressionHovers::Instance instance, const Frontend::TypedExpression& value) {
                if (value.type.index <= Frontend::TypeTable::inferred.index || value.target) return;
                usable = true;
                const auto& arg = details.checked(operand, instance);
                unchanged &= arg.conversions.empty();
                sameResult &= arg.type == value.type;
                if (const auto* prefix = std::get_if<Frontend::PrefixExpr>(&ast.exprs[operation.index].syntax);
                    prefix && session.names.text(prefix->operation) == "!" && session.types.table[arg.type].name == "bool")
                    sameResult = false;
            });
            if (!usable || !unchanged) return;
            if (auto type = details.sourceOperandType(operand); !type.empty()) {
                input = std::move(type);
                if (output && sameResult) *output = input;
            }
        }

        inline bool observedOperator(Frontend::ExprID id, Frontend::SourceRange at, std::string_view op, Frontend::ExprID left, std::optional<Frontend::ExprID> right,
            const Frontend::IndexExpr* index, bool assignment, bool cast, bool comparison) {
            if (details.instances[id.index].empty() || op == "&&" || op == "||") return false;
            const auto owner = details.sourceOperandType(left);
            const auto numericLiteral = [&](Frontend::ExprID id) {
                const auto* leaf = std::get_if<Frontend::LiteralExpr>(&ast.exprs[details.ungroup(id).index].syntax);
                return leaf && (leaf->tokenKind == Frontend::TokenKind::Integer || leaf->tokenKind == Frontend::TokenKind::Float);
            };
            const bool primitive = Frontend::TypeTable::width(owner);
            const bool otherPrimitive = right && Frontend::TypeTable::width(details.sourceOperandType(*right));
            const bool known = index ? !details.written(id).empty()
                : (primitive && (!right || otherPrimitive || numericLiteral(*right))) || (otherPrimitive && numericLiteral(left));
            bool custom = false, builtin = false;
            Target targets;
            for (const auto& [instance, value] : details.instances[id.index]) {
                if (value->type.index <= Frontend::TypeTable::inferred.index) continue;
                targets.record(value->target);
                targets.record(value->equalityOperator);
                custom |= value->target.has_value() || value->equalityOperator.has_value();
                builtin |= !value->target && !value->equalityOperator;
            }
            if (cast) {
                if (!custom || (targets.ref && !builtin && known)) return false;
                addDefinitions(at, Kind::Operator, targets);
                return true;
            }
            if (!builtin && targets.ref == expressions[id.index].definitionTarget.ref && targets.ref) return false;
            if (known && !custom) return false;
            ObservedHover candidates;
            if (!custom) candidates.rows.dependencies = details.dependencies(id);
            const bool independent = details.independentOperand(left) && (!right || details.independentOperand(*right))
                && (!index || details.independentOperand(index->index));
            for (const auto& [instance, value] : details.instances[id.index]) {
                if (value->type.index <= Frontend::TypeTable::inferred.index) continue;
                const auto context = independent ? nullptr : instance;
                const auto target = value->target ? value->target : value->equalityOperator;
                if (const auto* entry = target ? expressionTarget(*target) : nullptr) {
                    const auto docs = entry->documentation.value_or(entry->name);
                    const bool modified = entry->runtime && !entry->runtime->items.empty() && entry->runtime->items.front().mutableReceiver;
                    candidates.add(context, entry->signature, hover.documentation(docs), Kind::Operator, target, modified);
                    if (value->target && value->equalityOperator && value->target != value->equalityOperator) {
                        if (const auto* equality = expressionTarget(*value->equalityOperator))
                            candidates.add(context, equality->signature, hover.documentation(equality->documentation.value_or(equality->name)), Kind::Operator, value->equalityOperator);
                    }
                    continue;
                }
                const auto operand = [&](Frontend::ExprID expr) {
                    const auto& checked = details.checked(expr, instance);
                    return hover.spelling(checked.conversions.empty() ? checked.type : checked.conversions.back().target);
                };
                const auto from = operand(left);
                auto returns = assignment ? from : hover.spelling(value->type);
                if (from.empty() || returns.empty()) continue;
                std::string code;
                if (index) {
                    if (details.slicing(*index)) code = returns + " " + from + ":op[..](self, usize..usize range)";
                    else code = returns + "* " + from + ":op[](self, usize index)";
                }
                else if (right) {
                    auto other = operand(*right);
                    if (other.empty()) continue;
                    code = returns + " " + from + ":op" + std::string(op) + "(self, " + other + " other)";
                }
                else code = returns + " " + from + ":op" + std::string(op) + "(self)";
                candidates.add(context, std::move(code), "Built-in operator.", Kind::Operator);
            }
            if (!observed(at, candidates, Kind::Operator)) return false;
            if (comparison) {
                if (builtin) result.referenceSites.try_emplace(at.begin, Navigation::ReferenceSite{at, {}});
                else for (auto ref : targets.definitions)
                    if (const auto* entry = expressionTarget(ref)) referenceTarget(at, entry->name);
            }
            if (index) if (const auto close = details.token(source(index->index).end, ast.exprs[id.index].source.end, "]"))
                addDefinitions(*close, Kind::Operator, targets);
            return true;
        }

        inline void sliceEndUse(Frontend::ExprID id, const Frontend::IndexExpr& index) {
            const auto& bounds = ast.exprs[details.ungroup(index.index).index];
            const auto* range = std::get_if<Frontend::RangeExpr>(&bounds.syntax);
            if (!range || range->last) return;
            Target target;
            if (const auto* definition = details.definitionFacts[id.index]; definition && definition->sliceEndOperator)
                target.record(definition->sliceEndOperator);
            else details.each(id, [&](auto, const Frontend::TypedExpression& value) { target.record(value.sliceEndOperator); });
            if (target.definitions.empty()) return;
            const auto at = details.token(range->first ? source(*range->first).end : bounds.source.begin, bounds.source.end, "..");
            if (!at) return;
            operatorUse(*at, target);
            for (auto ref : target.definitions)
                if (const auto* entry = expressionTarget(ref)) referenceTarget(*at, entry->name);
        }

        inline void operation(std::size_t i) {
            const auto& node = ast.exprs[i];
            const auto& checked = expressions[i];
            if (const auto* branch = std::get_if<Frontend::IfExpr>(&node.syntax); branch && !branch->head.type)
                return conditionKeyword(node.source, branch->head.condition);
            if (const auto* iteration = std::get_if<Frontend::IterationExpr>(&node.syntax))
                return iterationKeyword(node.source.begin, iteration->operand);
            if (checked.builtin == "type-comparison") return;
            const auto target = checked.definitionTarget.ref ? checked.definitionTarget.ref : checked.target.ref;
            const auto* entry = target ? declarations.find(*target) : nullptr;
            if (entry && entry->kind != Kind::Operator) return;
            std::optional<Frontend::ExprID> left, right;
            auto start = node.source.begin;
            const auto* prefix = std::get_if<Frontend::PrefixExpr>(&node.syntax);
            const auto* assignment = std::get_if<Frontend::AssignmentExpr>(&node.syntax);
            const auto* cast = std::get_if<Frontend::ConversionExpr>(&node.syntax);
            const auto* index = std::get_if<Frontend::IndexExpr>(&node.syntax);
            if (index) sliceEndUse(Frontend::ExprID{i}, *index);
            if (const auto* binary = std::get_if<Frontend::BinaryExpr>(&node.syntax)) {
                left = binary->left;
                right = binary->right;
            }
            else if (assignment) {
                left = assignment->left;
                right = assignment->right;
            }
            else if (const auto* comparison = std::get_if<Frontend::ComparisonExpr>(&node.syntax)) {
                const auto* lhs = std::get_if<Frontend::ExprID>(&comparison->left);
                const auto* rhs = std::get_if<Frontend::ExprID>(&comparison->right);
                if (!lhs || !rhs) return;
                left = *lhs;
                right = *rhs;
            }
            else if (const auto* postfix = std::get_if<Frontend::PostfixExpr>(&node.syntax)) {
                const auto name = session.names.text(postfix->operation);
                if (name != "++" && name != "--") return;
                left = postfix->operand;
            }
            else if (index) left = index->operand;
            else if (cast) left = cast->operand;
            else if (prefix) left = prefix->operand;
            else return;
            if (!prefix) start = ast.exprs[left->index].source.end;
            const auto token = details.token(start, node.source.end);
            if (!token) return;
            auto op = declarations.text(*token);
            if (op == "in" || op == "dup" || op == "=" || op == ":=") return;
            if (assignment && op.ends_with('=')) op.pop_back();
            if (op == "!=") op = "==";
            const bool inclusive = op == ">=" || op == "<=";
            if (inclusive) op.pop_back();
            const bool friendlyPrefix = prefix && !entry && (op == "&" || op == "*" || op == "+" || op == "~");
            if (!friendlyPrefix && observedOperator(Frontend::ExprID{i}, *token, op, *left, right, index, assignment != nullptr,
                cast != nullptr, std::holds_alternative<Frontend::ComparisonExpr>(node.syntax))) return;
            if (friendlyPrefix) return prefixOperation(Frontend::ExprID{i}, *token, *prefix, op);
            if (checked.target.ambiguous) return;
            Navigation::Hover value{*token};
            if (entry) {
                if (std::holds_alternative<Frontend::ComparisonExpr>(node.syntax)) referenceTarget(*token, entry->name);
                if (assignment) addItem(*token, *entry);
                else insert(*token, *entry, checked.type, false, checked.calls);
                if (index) {
                    if (auto close = details.token(source(index->index).end, node.source.end, "]")) addItem(*close, *entry);
                }
                const auto declaredOnRight = entry->runtime && !entry->runtime->items.empty() && !entry->runtime->items.front().receiver;
                const auto receiver = right && (declaredOnRight || checked.comparisonReversed) ? *right : *left;
                value = hover.describe(*token, *entry, checked.type, checked.calls, details.receiverContext(*entry, receiver));
                if (checked.equality.ref) {
                    if (const auto* equality = declarations.find(*checked.equality.ref)) {
                        const auto equalityReceiver = right && checked.equalityReversed ? *right : *left;
                        referenceTarget(*token, equality->name);
                        append(value, hover.describe(*token, *equality, {}, checked.equalityCalls, details.receiverContext(*equality, equalityReceiver)));
                    }
                }
            }
            if (cast && !entry) return;
            if (!entry || checked.builtin == "inclusive-comparison") {
                const auto& lhs = expressions[left->index];
                auto owner = hover.spelling(lhs.converted);
                auto other = right ? hover.spelling(expressions[right->index].converted) : std::string{};
                auto returns = hover.spelling(checked.type);
                if (!entry && op != "&&" && op != "||") {
                    const bool comparison = std::holds_alternative<Frontend::ComparisonExpr>(node.syntax);
                    const auto writtenLeft = details.sourceOperandType(*left);
                    const bool symbolicResult = !comparison && (!right || op == "<<" || op == ">>"
                        || writtenLeft == details.sourceOperandType(*right)
                        || ((op == "+" || op == "-") && writtenLeft.ends_with('*')));
                    symbolicOperand(Frontend::ExprID{i}, *left, owner, symbolicResult ? &returns : nullptr);
                    if (right) symbolicOperand(Frontend::ExprID{i}, *right, other);
                }
                if (index) {
                    // The checker may only have seen one instantiation of T[].
                    // Use the same element spelling as the receiver's hover.
                    if (auto element = details.written(Frontend::ExprID{i}); !element.empty()) {
                        owner = details.written(*left);
                        returns = std::move(element);
                    }
                }
                if (op == "&&" || op == "||") {
                    if (returns != "bool") return;
                }
                else if (owner.empty() || returns.empty() || (right && other.empty())) return;
                if (assignment) returns = owner;
                auto builtin = [&](std::string signature) {
                    append(value, {*token, std::move(signature), "Built-in operator."});
                };
                if (prefix && op == "!" && lhs.condition.ref) {
                    operatorUse(*token, lhs.condition);
                    append(value, condition(*token, *left));
                }
                else if (index) {
                    if (details.slicing(*index)) builtin(returns + " " + owner + ":op[..](self, usize..usize range)");
                    else builtin(returns + "* " + owner + ":op[](self, usize index)");
                }
                else if (right && (op == "&&" || op == "||")) {
                    Target testOperator;
                    for (auto operand : {*left, *right}) {
                        const auto& expr = expressions[operand.index];
                        testOperator.record(expr.condition.ref);
                        if (session.types.table[expr.type].name == "bool") continue;
                        auto test = condition(*token, operand);
                        // The logical operator below supplies the built-in note once.
                        if (!expr.condition.ref) test.documentation.clear();
                        append(value, test);
                    }
                    if (!testOperator.ambiguous && !lhs.condition.ambiguous && !expressions[right->index].condition.ambiguous)
                        operatorUse(*token, testOperator);
                    builtin("bool bool:op" + op + "(self, bool other)");
                }
                else if (right) {
                    auto binary = [&](std::string_view name) {
                        builtin(returns + " " + owner + ":op" + std::string(name) + "(self, " + other + " other)");
                    };
                    if (!entry) binary(op);
                    if (inclusive) binary("==");
                }
                else
                    builtin(returns + " " + owner + ":op" + op + (op == "++" || op == "--" ? "(self!)" : "(self)"));
            }
            if (!value.code.empty()) result.hovers.insert_or_assign(token->begin, std::move(value));
        }
    };
} // namespace AOO::LSP