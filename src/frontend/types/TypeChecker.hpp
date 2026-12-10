#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "GenericFunction.hpp"
#include "IntegerCoverage.hpp"
#include "IntegerValue.hpp"
#include "LiteralEvaluator.hpp"
#include "LiteralTyper.hpp"
#include "resolve/NameIndex.hpp"
#include "semanticTypes.hpp"

namespace AOO {
    struct TypeChecker {
        const NameIndex& index;
        const std::map<FileID, FileNames>& names;
        const Interner& interner;

        inline TypeChecker(const NameIndex& index, const std::map<FileID, FileNames>& names, const Interner& interner)
            : index(index), names(names), interner(interner) {}

        inline ProgramTypes check() {
            for (const auto& [file, input] : index.files) {
                result.files[file].expressions.resize(input->ast.exprs.size());
                literalSubtrees[file].resize(input->ast.exprs.size());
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
                    if (ref != members.duplications.front()) fail(ast(ref.file).decls[ref.declaration.index].source, "own.duplicate-dup", "This type already declares a dup mode.");
                for (auto ref : members.conditions) owners.emplace(Site{ref.file, ref.declaration.index}, owner);
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) collectGeneric(file, id);
            for (const auto& [owner, members] : index.members) {
                const auto& node = ast(owner.first).decls[owner.second].syntax;
                const auto* r = std::get_if<TypeDecl>(&node);
                const auto& params = r ? r->parameters : std::get<EnumDecl>(node).parameters;
                if (!params || std::ranges::any_of(params->items, [&](const auto& p) {
                    return !p.name || p.pack || !p.category || interner.text(*p.category) != "type" || p.constraint;
                })) continue;
                for (const auto& p : params->items) {
                    const auto& n = *p.name;
                    const auto placeholder = result.table.intern({TypeForm::Parameter, std::string(interner.text(n.symbol)), {}, {}, owner});
                    typeParameters[owner].parameters.push_back(placeholder);
                    global.bindings.emplace(Site{owner.first, n.at.source.begin}, placeholder);
                }
            }
            for (auto& [site, generic] : generics) {
                const auto& fn = std::get<FunctionDecl>(ast(site.first).decls[site.second].syntax);
                generic.signature = signature(site.first, fn.result, fn.parameters, TypeForm::Closure);
                for (const auto& param : fn.comptimeParameters->items)
                    generic.defaults.push_back(param.defaults.empty() ? deferred : typeArgument(site.first, param.defaults.front()));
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
                            fail(tree.exprs[i].source, "own.dup-cycle", "This condition depends on the dup mode it defines.");
                    }
                }
            }
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, false);
            for (const auto& [file, input] : index.files)
                for (auto id : input->ast.declarations) declaration(file, id, true);
            std::set<ID> inspected, visiting;
            for (const auto& [owner, members] : index.members) {
                const auto value = declarationType({owner.first, DeclID{owner.second}});
                if (value == deferred || value == error) continue;
                checkLayout(value, inspected, visiting);
            }
            for (std::size_t i = 0; i < result.instances.size(); ++i) checkInstance(i);
            auto checkedInstances = result.instances.size();
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                duplication(id);
                const auto* m = membersOf(id);
                if (!m || result.table[id].parts.empty() || !concreteType(id) || m->destructors.empty()) continue;
                const auto ref = m->destructors.front();
                result.destructorInstances[id] = result.instances.size();
                FunctionInstance specialized{ast(ref.file).decls[ref.declaration.index].source, ref.declaration, result.table[id].parts, {}, {}};
                specialized.owner = id;
                result.instances.push_back(std::move(specialized));
                while (checkedInstances < result.instances.size()) checkInstance(checkedInstances++);
            }
            for (std::size_t i = 0; i < result.table.entries.size(); ++i) {
                const ID id{i};
                const auto* m = membersOf(id);
                if (m && m->enumeration && !result.table[id].parts.empty() && concreteType(id))
                    for (auto ref : m->blocks) checkEnum(ref, std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax), id);
            }
            return std::move(result);
        }

    private:
        using ID = SemanticTypeID;
        using Site = std::pair<FileID, std::size_t>;
        using Key = std::tuple<FileID, std::size_t, std::size_t>;
        static inline constexpr auto deferred = TypeTable::deferred;
        static inline constexpr auto error = TypeTable::error;
        static inline constexpr auto inferred = TypeTable::inferred;

        ProgramTypes result;
        std::map<Site, Site> owners;
        ID returnType = deferred;
        bool wrapping = false;
        enum struct ControlKind { Loop, Statement, Value };
        struct ControlFrame {
            ControlKind kind;
            std::optional<SpelledName> label;
            ControlTarget target;
            ID expected = deferred;
            ID value = deferred;
            bool exits = false;
            std::vector<ExprID> values{};
        };
        std::vector<ControlFrame> controls;
        bool reachable = true;
        std::map<std::pair<FunctionInstance*, Site>, std::uint64_t> constantsByBinding;
        std::set<Site> mutableVoidWarnings;
        std::map<FileID, std::vector<std::optional<bool>>> literalSubtrees;
        struct Scope {
            std::map<Site, ID> bindings;
            std::map<Site, ID> syntaxTypes;
            std::map<Key, ID> declared;
            std::set<Key> active;
            std::set<Key> initialized;
        };
        Scope global, local;
        FunctionInstance* current = nullptr;
        std::size_t currentID = 0;
        std::map<Site, GenericFunction> generics, typeParameters;
        std::map<ID, SourceRange> instantiationSites;
        std::set<ID> evaluatingDup;
        std::set<Site> circularDup;
        std::map<std::pair<Site, std::vector<ID>>, std::size_t> instanceIDs;

        inline Scope& scope(SourceRange at) { return current && current->contains(at) ? local : global; }
        inline TypedExpression& record(FileID file, ExprID id) {
            return result.expression(ast(file).exprs[id.index].source, id, current);
        }

        inline void collectGeneric(FileID file, DeclID id) {
            const auto& syntax = ast(file).decls[id.index].syntax;
            if (const auto* exported = std::get_if<ExportDecl>(&syntax)) {
                collectGeneric(file, exported->declaration);
                return;
            }
            const auto* fn = std::get_if<FunctionDecl>(&syntax);
            if (!fn || !fn->name || !fn->comptimeParameters || fn->condition) return;
            const auto& params = fn->comptimeParameters->items;
            if (std::ranges::any_of(params, [&](const ComptimeParameter& p) {
                return !p.name || p.pack || !p.category || interner.text(*p.category) != "type" || p.constraint;
            })) return;
            const Site owner{file, id.index};
            auto& generic = generics[owner];
            for (const auto& param : params) {
                const auto& name = *param.name;
                auto placeholder = result.table.intern({TypeForm::Parameter, std::string(interner.text(name.symbol)), {}, {}, owner});
                generic.parameters.push_back(placeholder);
                global.bindings.emplace(Site{file, name.at.source.begin}, placeholder);
            }
        }

        inline void checkInstance(std::size_t instanceID) {
            auto& instance = result.instances[instanceID];
            current = &instance;
            currentID = instanceID;
            const auto file = instance.source.file;
            if (instance.owner) {
                const auto& d = std::get<DestructorDecl>(ast(file).decls[instance.declaration.index].syntax);
                bind(d.receiver, d.mutableReceiver ? result.table.wrap(TypeForm::Mutable, *instance.owner) : *instance.owner);
                const auto saved = std::exchange(returnType, result.table.primitive("void"));
                statement(file, d.body, returnType);
                returnType = saved;
                current = nullptr;
                local = {};
                return;
            }
            const auto& fn = std::get<FunctionDecl>(ast(file).decls[instance.declaration.index].syntax);
            for (std::size_t i = 0; i < instance.arguments.size(); ++i)
                bind(fn.comptimeParameters->items[i].name, instance.arguments[i]);
            const auto firstDiagnostic = result.diagnostics.size();
            functionBody(file, fn, instance.signature);
            if (result.diagnostics.size() > firstDiagnostic) {
                std::string specialization(interner.text(fn.name->symbol));
                specialization += "<";
                for (std::size_t i = 0; i < instance.arguments.size(); ++i) {
                    if (i) specialization += ", ";
                    specialization += result.table.spelling(instance.arguments[i]);
                }
                for (auto i = firstDiagnostic; i < result.diagnostics.size(); ++i)
                    if (instance.contains(result.diagnostics[i].range)) result.diagnostics[i].message += " In " + specialization + ">.";
            }
            current = nullptr;
            local = {};
        }

        inline const AST& ast(FileID file) const { return index.files.at(file)->ast; }
        inline ID fail(SourceRange at, std::string code, std::string message) {
            if (!index.files.at(at.file)->hasError(at))
                result.diagnostics.push_back({std::move(code), std::move(message), at});
            return error;
        }
        inline void bind(const std::optional<SpelledName>& name, ID type) {
            if (!name) return;
            const auto at = name->at.source;
            if (scope(at).bindings.emplace(Site{at.file, at.begin}, type).second) {
                auto& declarations = current && current->contains(at) ? current->declarations : result.files.at(at.file).declarations;
                declarations.push_back({name->symbol, at, type});
            }
        }

        template<typename NodeID>
        inline const NameUse* use(FileID file, NodeID id) const {
            const auto& resolved = names.at(file);
            const auto& entries = [&]() -> const auto& {
                if constexpr (std::is_same_v<NodeID, TypeID>) return resolved.types;
                else return resolved.expressions;
            }();
            const auto& items = entries[id.index];
            return items.empty() ? nullptr : &resolved.uses[items.back()];
        }

        static inline const DeclarationRef* identityOf(const NameTarget& target) {
            return target.identity ? std::get_if<DeclarationRef>(&*target.identity) : nullptr;
        }

        inline const DeclarationRef* identity(const NameUse* entry) const {
            if (!entry || !entry->target.identity) return nullptr;
            return std::get_if<DeclarationRef>(&*entry->target.identity);
        }

        inline ID nominal(DeclarationRef ref, const SpelledName& name) {
            const auto module = index.graph.files.at(ref.file).module;
            const auto& blocks = index.graph.modules[module.index].blocks;
            if (const auto it = blocks.find(name.symbol); it != blocks.end()) ref = it->second.front();
            std::string spelling(interner.text(name.symbol));
            auto ancestor = module;
            while (index.graph.modules[ancestor.index].parent) {
                const auto& part = index.graph.modules[ancestor.index];
                spelling = std::string(interner.text(*part.name)) + ":" + spelling;
                ancestor = *part.parent;
            }
            return result.table.intern({TypeForm::Nominal, std::move(spelling), {}, {}, Site{ref.file, ref.declaration.index}});
        }

        inline ID signature(FileID file, TypeID returns, const Parameters& params, TypeForm form, ID receiverType = deferred) {
            SemanticType shape{form, {}, {type(file, returns)}};
            if (result.table.inferredArray(shape.parts.front())) return fail(ast(file).types[returns.index].source, "type.array-length", "A return type needs a fixed array length.");
            for (const auto& param : params.items) {
                if (param.pack || (!param.type && !param.receiver)) return deferred;
                const auto parameter = param.receiver ? receiverType : type(file, *param.type);
                if (param.receiver && parameter == deferred) return deferred;
                if (result.table.inferredArray(parameter)) return fail(param.at.source, "type.array-length", "A runtime parameter needs a fixed array length.");
                shape.parts.push_back(param.transfer ? result.table.valueType(parameter) : param.mutableReceiver ? result.table.wrap(TypeForm::Mutable, parameter) : parameter);
                shape.transfers.push_back(param.transfer);
            }
            return callableType(std::move(shape));
        }

        inline ID callableType(SemanticType shape) {
            for (auto part : shape.parts)
                if (part == deferred || part == inferred || part == error) return part == error ? error : deferred;
            return result.table.intern(std::move(shape));
        }

        inline ID ownerType(FileID file, DeclID id) {
            const auto it = owners.find({file, id.index});
            return it == owners.end() ? deferred : declarationType({it->second.first, DeclID{it->second.second}});
        }

        inline ID specializeType(ID owner, ID pattern) {
            const auto& shape = result.table[owner];
            if (shape.parts.empty() || !shape.declaration || !typeParameters.contains(*shape.declaration)) return pattern;
            return typeParameters.at(*shape.declaration).substitute(result.table, pattern, shape.parts);
        }
        inline ID appliedType(FileID file, const NameUse* name, const ComptimeArgumentList& args) {
            if (name && name->target.kind == "CKeywordType")
                return fail(args.at.source, "type.argument-count", "A C keyword type takes no compile-time arguments.");
            const auto* ref = identity(name);
            if (!ref) return deferred;
            const Site key{ref->file, ref->declaration.index};
            if (!typeParameters.contains(key) || args.items.size() != typeParameters.at(key).parameters.size()) return deferred;
            const auto& node = ast(ref->file).decls[ref->declaration.index].syntax;
            const auto* rec = std::get_if<TypeDecl>(&node);
            const auto& n = rec ? rec->name : std::get<EnumDecl>(node).name;
            if (!n) return deferred;
            auto shape = result.table[nominal(*ref, *n)];
            for (const auto& item : args.items) {
                const auto* arg = std::get_if<ComptimeArgument>(&item);
                if (!arg || !arg->value || arg->name || arg->expansion || arg->useDefault) return deferred;
                auto part = typeArgument(file, *arg->value);
                if (part.index <= inferred.index) return deferred;
                shape.parts.push_back(part);
            }
            const auto id = result.table.intern(std::move(shape));
            instantiationSites.try_emplace(id, args.at.source);
            return id;
        }
        inline std::optional<std::pair<TypeOrExpr, bool>> dupQuery(FileID file, ExprID id) const {
            const auto* p = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax);
            if (!p || !p->segment.name) return {};
            const auto name = interner.text(p->segment.name->symbol);
            if (name != "dup_auto" && name != "dup_void") return {};
            if (const auto* base = std::get_if<ExprID>(&p->base)) {
                const auto* scope = std::get_if<PathExpr>(&ast(file).exprs[base->index].syntax);
                if (scope && scope->segment.name && interner.text(scope->segment.name->symbol) == "type") return std::pair{scope->base, name == "dup_auto"};
            }
            if (const auto* base = std::get_if<TypeID>(&p->base)) {
                const auto* scope = std::get_if<PathType>(&ast(file).types[base->index].syntax);
                if (scope && scope->segment.name && interner.text(scope->segment.name->symbol) == "type") return std::pair{TypeOrExpr{scope->base}, name == "dup_auto"};
            }
            return {};
        }
        inline std::optional<bool> dupCondition(FileID file, ExprID expr, ID owner) {
            const auto& node = ast(file).exprs[expr.index];
            if (auto q = dupQuery(file, expr)) {
                const auto type = specializeType(owner, typeArgument(file, q->first));
                if (evaluatingDup.contains(type) || (result.table[type].declaration == result.table[owner].declaration && !result.table[type].parts.empty() && !hasTypeArgument(owner, type))) {
                    if (circularDup.emplace(file, expr.index).second) fail(node.source, "own.dup-cycle", "This condition depends on the dup mode it defines.");
                    return false;
                }
                if (type.index <= inferred.index) return {};
                return duplication(type) == (q->second ? DupMode::Implicit : DupMode::Disabled);
            }
            if (const auto* g = std::get_if<GroupExpr>(&node.syntax)) return dupCondition(file, g->expression, owner);
            if (const auto* p = std::get_if<PrefixExpr>(&node.syntax); p && interner.text(p->operation) == "!") {
                auto v = dupCondition(file, p->operand, owner);
                if (v) return !*v;
            }
            if (const auto* b = std::get_if<BinaryExpr>(&node.syntax)) {
                const auto op = interner.text(b->operation);
                if (op == "&&" || op == "||") {
                    auto left = dupCondition(file, b->left, owner);
                    if (left && (*left == (op == "||"))) return left;
                    if (left) return dupCondition(file, b->right, owner);
                }
            }
            if (const auto* test = std::get_if<ComparisonExpr>(&node.syntax)) {
                const auto* left = std::get_if<ExprID>(&test->left);
                const auto* right = std::get_if<ExprID>(&test->right);
                const auto op = interner.text(test->operation);
                if ((op == "==" || op == "!=") && (!left || !right || namesType(file, *left) || namesType(file, *right))) {
                    const auto a = specializeType(owner, typeArgument(file, test->left));
                    const auto b = specializeType(owner, typeArgument(file, test->right));
                    if (concreteType(a) && concreteType(b)) return (a == b) == (op == "==");
                } else if (left && right) {
                    auto constants = literals(file);
                    if (constants.matches(*left) && constants.matches(*right)) constants.compare(expr, *left, *right, op);
                }
            }
            const auto* literal = std::get_if<LiteralExpr>(&node.syntax);
            if (const auto* name = std::get_if<NameExpr>(&node.syntax); name && name->name) {
                const auto word = interner.text(name->name->symbol);
                if (word == "true" || word == "false") return word == "true";
            }
            if (literal && interner.text(literal->spelling) == "true") return true;
            if (literal && interner.text(literal->spelling) == "false") return false;
            if (auto value = record(file, expr).constantBits) return *value != 0;
            return {};
        }
        inline bool concreteType(ID id) const {
            const auto& shape = result.table[id];
            if (id.index <= inferred.index || shape.form == TypeForm::Parameter ||
                (shape.form == TypeForm::Nominal && shape.parts.empty() && shape.declaration && typeParameters.contains(*shape.declaration))) return false;
            return std::ranges::all_of(shape.parts, [&](ID part) { return concreteType(part); }) &&
                std::ranges::all_of(shape.captures, [&](ID capture) { return concreteType(capture); });
        }
        inline bool hasTypeArgument(ID owner, ID argument) const {
            return std::ranges::any_of(result.table[owner].parts, [&](ID part) {
                return part == argument || hasTypeArgument(part, argument);
            });
        }
        inline DupMode duplication(ID id) {
            id = result.table.valueType(id);
            if (auto it = result.duplication.find(id); it != result.duplication.end()) return it->second;
            // Recursive by-value records are diagnosed by layout checking.
            auto& mode = result.duplication[id] = DupMode::Explicit;
            const auto shape = result.table[id];
            switch (shape.form) {
                case TypeForm::Array: case TypeForm::Nullable: return mode = duplication(shape.parts.front());
                case TypeForm::Closure:
                    if (shape.captures.empty()) return mode = DupMode::Implicit;
                    return mode = std::ranges::any_of(shape.captures, [&](ID cap) { return duplication(cap) == DupMode::Disabled; }) ? DupMode::Disabled : DupMode::Explicit;
                case TypeForm::Primitive: case TypeForm::Literal: case TypeForm::Slice:
                case TypeForm::Pointer: case TypeForm::Range: case TypeForm::InclusiveRange: return mode = DupMode::Implicit;
                case TypeForm::Iterator: return mode = DupMode::Disabled;
                case TypeForm::Nominal: break;
                default: return mode;
            }
            const auto* members = membersOf(id);
            if (!members || !concreteType(id)) return mode;
            bool disabled = !members->destructors.empty(), automatic = true;
            auto child = [&](ID type) {
                const auto item = duplication(type);
                disabled |= item == DupMode::Disabled;
                automatic &= item == DupMode::Implicit;
            };
            // A by-value cycle through an expanding instantiation cannot produce a finite layout.
            for (auto parent : evaluatingDup) if (result.table[parent].declaration == shape.declaration &&
                !hasTypeArgument(parent, id)) {
                if (instantiationSites.contains(parent)) fail(instantiationSites.at(parent), "type.layout-cycle", "This instantiation has a recursive by-value field.");
                return mode;
            }
            evaluatingDup.insert(id);
            for (auto field : members->fields) {
                const auto concrete = specializeType(id, declarationType(field));
                result.fieldTypes[{id, field.file, field.declaration.index, field.declarator}] = concrete;
                child(concrete);
            }
            for (auto ref : members->blocks) {
                const auto* e = std::get_if<EnumDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                if (!e) continue;
                for (const auto& item : e->body.variants) {
                    const auto* v = std::get_if<Variant>(&item);
                    if (v && v->payload) {
                        const auto payload = specializeType(id, type(ref.file, *v->payload));
                        child(payload);
                        if (duplication(payload) != DupMode::Implicit && result.table[enumTag(*members)].name == "void")
                            fail(v->at.source, "own.untagged-payload", "An untagged payload must have implicit dup.");
                    }
                }
                if (result.table[enumTag(*members)].name == "void") mode = DupMode::Implicit;
            }
            if (!members->duplications.empty()) {
                const auto ref = members->duplications.front();
                const auto& node = ast(ref.file).decls[ref.declaration.index];
                const auto& d = std::get<DupDecl>(node.syntax);
                const auto applies = d.condition ? dupCondition(ref.file, d.condition->expression, id) : std::optional{true};
                if (!applies) fail(node.source, "own.dup-condition", "The dup condition must evaluate to a compile-time boolean for this type.");
                if (d.mode && applies.value_or(false)) {
                    if (interner.text(*d.mode) == "void") disabled = true;
                    else if (disabled || !automatic) fail(instantiationSites.contains(id) ? instantiationSites.at(id) : node.source, "own.invalid-auto-dup", "Implicit dup requires implicit dup for every component and no destructor.");
                    else mode = DupMode::Implicit;
                }
            }
            evaluatingDup.erase(id);
            return disabled ? mode = DupMode::Disabled : mode;
        }

        inline ID declarationType(DeclarationRef ref) {
            const auto [file, id, slot] = ref;
            const Key key{file, id.index, slot};
            const auto& node = ast(file).decls[id.index];
            auto& [bindings, syntaxTypes, declared, active, initialized] = scope(node.source);
            if (const auto it = declared.find(key); it != declared.end()) return it->second;
            if (!active.insert(key).second)
                return fail(node.source, "type.declaration-cycle", "The type of this declaration depends on itself.");
            const auto& syntax = node.syntax;
            ID answer = deferred;
            if (const auto* alias = std::get_if<AliasDecl>(&syntax)) {
                if (!alias->trait && !alias->parameters) answer = type(file, alias->target);
            }
            else if (const auto* named = std::get_if<TypeDecl>(&syntax)) {
                if (named->name && !named->parameters) answer = nominal(ref, *named->name);
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                if (enumeration->name && !enumeration->parameters) answer = nominal(ref, *enumeration->name);
            }
            else if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                if (!fn->comptimeParameters && !fn->condition)
                    answer = signature(file, fn->result, fn->parameters, TypeForm::Closure, ownerType(file, id));
            }
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) answer = type(file, fields->type);
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                const auto& item = vars->declarators[slot];
                if (!item.comptimeParameters) {
                    answer = type(file, vars->type);
                    const auto value = result.table.valueType(answer);
                    if (value == inferred || result.table.inferredArray(value)) {
                        initialized.insert(key);
                        auto initial = expression(file, item.initializer, value);
                        const auto* assignment = std::get_if<AssignmentExpr>(&ast(file).exprs[ungroup(file, item.initializer).index].syntax);
                        if (assignment && interner.text(assignment->operation) == ":=" && result.table[initial].name == "void")
                            initial = fail(item.at.source, "own.transfer-value", "A transfer does not produce a value to bind.");
                        answer = result.table[answer].form == TypeForm::Mutable ? result.table.wrap(TypeForm::Mutable, initial) : initial;
                    }
                }
            }
            active.erase(key);
            declared.emplace(key, answer);
            return answer;
        }

        inline ID resolved(const NameUse* entry, bool asType, ID expected) {
            if (!entry || !entry->name) return deferred;
            const auto& target = entry->target;
            const auto word = interner.text(*entry->name);
            if (target.status == NameStatus::Error) return error;
            if (target.status == NameStatus::Builtin) {
                if (asType && detail::isPrimitiveTypeName(word)) return result.table.primitive(word);
                if (!asType && (word == "true" || word == "false")) return result.table.primitive("bool");
                return fail(entry->range, "type.name-category", "A type name cannot be used as a value here.");
            }
            if (target.identity && std::holds_alternative<ModuleID>(*target.identity))
                return fail(entry->range, "type.name-category", "This name denotes a module.");
            if (target.identity) {
                if (const auto* keyword = std::get_if<CKeywordType>(&*target.identity))
                    return asType ? result.table.primitive(keyword->primitive)
                        : fail(entry->range, "type.name-category", "A type name cannot be used as a value here.");
            }
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                const bool isType = std::holds_alternative<TypeDecl>(decl) || std::holds_alternative<EnumDecl>(decl)
                    || std::holds_alternative<AliasDecl>(decl) || std::holds_alternative<TraitDecl>(decl);
                if (asType != isType && target.kind != "variant")
                    return fail(entry->range, "type.name-category", asType ? "This name does not denote a type." : "This name does not denote a value.");
                return declarationType(*ref);
            }
            if (target.status == NameStatus::Local && target.binding) {
                const auto& bindings = scope(*target.binding).bindings;
                if (auto it = bindings.find({target.binding->file, target.binding->begin}); it != bindings.end()) {
                    if ((target.kind == "alias" || target.kind == "comptime-parameter") != asType) return fail(entry->range, "type.name-category", "The name has the wrong category here.");
                    return current && current->owner ? specializeType(*current->owner, it->second) : it->second;
                }
            }
            if (target.status == NameStatus::None) {
                const auto& shape = result.table[expected];
                if (shape.declaration) {
                    const auto it = index.members.find(*shape.declaration);
                    if (it != index.members.end() && !it->second.complete) return deferred;
                }
                return fail(entry->range, "type.unknown-name", "No binding for '" + std::string(word) + "' in this context.");
            }
            return deferred;
        }

        inline void warnExplicitMutableVoid(FileID file, TypeOrExpr operand, SourceRange at) {
            if (const auto* id = std::get_if<TypeID>(&operand)) {
                auto typeID = *id;
                while (const auto* group = std::get_if<GroupType>(&ast(file).types[typeID.index].syntax)) typeID = group->type;
                const auto* token = std::get_if<BuiltinType>(&ast(file).types[typeID.index].syntax);
                if (!token || interner.text(token->spelling) != "void") return;
            }
            else {
                const auto& node = ast(file).exprs[ungroup(file, std::get<ExprID>(operand)).index];
                const auto* token = std::get_if<LiteralExpr>(&node.syntax);
                if (!token || interner.text(token->spelling) != "void") return;
            }
            if (mutableVoidWarnings.emplace(file, at.begin).second)
                result.diagnostics.push_back({"type.redundant-void-mutability", "The '!' on void has no effect.", at, {}, DiagnosticSeverity::Warning});
        }

        inline ID typeArgument(FileID file, TypeOrExpr operand) {
            if (const auto* id = std::get_if<TypeID>(&operand)) return type(file, *id);
            const auto id = std::get<ExprID>(operand);
            const auto& node = ast(file).exprs[id.index];
            if (const auto* wrapped = std::get_if<TypeOperandExpr>(&node.syntax)) return type(file, wrapped->type);
            if (const auto* group = std::get_if<GroupExpr>(&node.syntax)) return typeArgument(file, group->expression);
            if (const auto* literal = std::get_if<LiteralExpr>(&node.syntax); literal && interner.text(literal->spelling) == "void")
                return result.table.primitive("void");
            if (const auto* args = typeArguments(file, id)) return appliedType(file, use(file, id), *args);
            if (std::holds_alternative<NameExpr>(node.syntax) || std::holds_alternative<PathExpr>(node.syntax))
                return resolved(use(file, id), true, deferred);
            // The parser preserves ambiguous type/value syntax until the parameter category is known.
            if (const auto* postfix = std::get_if<PostfixExpr>(&node.syntax); postfix && interner.text(postfix->operation) == "!") {
                warnExplicitMutableVoid(file, postfix->operand, node.source);
                return result.table.wrap(TypeForm::Mutable, typeArgument(file, postfix->operand));
            }
            if (const auto* array = std::get_if<IndexExpr>(&node.syntax); array && !array->slice)
                return arrayType(file, typeArgument(file, array->operand), array->index);
            if (const auto* range = std::get_if<RangeExpr>(&node.syntax); range && range->first && range->last)
                return rangeType(node.source, typeArgument(file, *range->first), typeArgument(file, *range->last), range->inclusive);
            if (const auto* fn = std::get_if<CallExpr>(&node.syntax)) {
                SemanticType shape{TypeForm::Function, {}, {typeArgument(file, fn->callee)}};
                for (const auto& arg : fn->arguments.items) {
                    if (!arg.value || arg.name || arg.expansion || arg.useDefault)
                        return fail(arg.at.source, "type.argument-type", "A function type requires parameter types here.");
                    auto value = *arg.value;
                    const auto* prefix = std::get_if<PrefixExpr>(&ast(file).exprs[value.index].syntax);
                    const bool transfer = prefix && interner.text(prefix->operation) == "~";
                    shape.transfers.push_back(transfer);
                    shape.parts.push_back(typeArgument(file, transfer ? prefix->operand : value));
                }
                return callableType(std::move(shape));
            }
            return fail(node.source, "type.argument-type", "This compile-time argument must be a type.");
        }

        inline ID type(FileID file, TypeID id) {
            const Site key{file, id.index};
            auto& syntaxTypes = scope(ast(file).types[id.index].source).syntaxTypes;
            if (const auto found = syntaxTypes.find(key); found != syntaxTypes.end()) return found->second;
            auto resolvedType = readType(file, id);
            syntaxTypes.emplace(key, resolvedType);
            return resolvedType;
        }
        inline ID readType(FileID file, TypeID id) {
            const auto& node = ast(file).types[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorType>(syntax) || index.files.at(file)->hasError(node.source)) return error;
            if (const auto* builtin = std::get_if<BuiltinType>(&syntax)) {
                const auto name = interner.text(builtin->spelling);
                return name == "auto" ? inferred : result.table.primitive(name);
            }
            if (const auto* of = std::get_if<TypeOf>(&syntax)) return expression(file, of->expression);
            if (const auto* named = std::get_if<NamedType>(&syntax))
                return named->arguments ? appliedType(file, use(file, id), *named->arguments) : resolved(use(file, id), true, deferred);
            if (const auto* path = std::get_if<PathType>(&syntax))
                return path->segment.arguments ? appliedType(file, use(file, id), *path->segment.arguments) : resolved(use(file, id), true, deferred);
            if (const auto* group = std::get_if<GroupType>(&syntax)) return type(file, group->type);
            if (const auto* qual = std::get_if<QualifierType>(&syntax)) {
                const auto op = interner.text(qual->qualifier);
                if (op != "!" && op != "?" && op != "*") return deferred;
                const auto operand = typeArgument(file, qual->type);
                if (result.table[operand].name == "^")
                    return fail(node.source, "type.noreturn-attribute", "NoReturn only appears as a direct return type.");
                if (op == "?" && operand != error && operand != deferred && result.table[operand].form != TypeForm::Pointer
                    && result.table[operand].form != TypeForm::Closure)
                    return fail(node.source, "type.nullable-type", "Only a pointer or a closure without captures can be nullable.");
                return result.table.wrap(op == "!" ? TypeForm::Mutable : op == "?" ? TypeForm::Nullable : TypeForm::Pointer, operand);
            }
            if (const auto* range = std::get_if<RangeType>(&syntax)) {
                return rangeType(node.source, type(file, range->first), type(file, range->last), range->inclusive);
            }
            if (const auto* slice = std::get_if<SliceType>(&syntax)) return result.table.wrap(TypeForm::Slice, typeArgument(file, slice->element));
            if (const auto* array = std::get_if<ArrayType>(&syntax)) {
                auto element = typeArgument(file, array->element);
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
            if (const auto* fn = std::get_if<FunctionType>(&syntax)) return signature(file, fn->result, fn->parameters, TypeForm::Function);
            if (const auto* fn = std::get_if<ClosureType>(&syntax)) {
                const auto sig = signature(file, fn->result, fn->parameters, TypeForm::Closure);
                if (sig.index <= inferred.index || fn->captures.empty()) return sig;
                auto shape = result.table[sig];
                for (auto c : fn->captures) shape.captures.push_back(type(file, c));
                return result.table.intern(std::move(shape));
            }
            return deferred;
        }

        inline ID arrayType(FileID file, ID element, ExprID bound) {
            if (element == deferred || element == error) return element;
            const auto lengthType = expression(file, bound);
            const auto& shape = result.table[lengthType];
            if (shape.form == TypeForm::Primitive && !shape.name.starts_with('u'))
                return fail(ast(file).exprs[bound.index].source, "type.array-length", "An array length must be an unsigned integer.");
            if (lengthType == error) return error;
            const auto length = record(file, bound).constantBits;
            return length && shape.name.starts_with('u') ? result.table.wrap(TypeForm::Array, element, length) : deferred;
        }

        inline ID rangeType(SourceRange at, ID first, ID last, bool inclusive) {
            if (first == error || last == error) return error;
            if (first == deferred || last == deferred) return deferred;
            if (first != last || (!integerType(first) && result.table[first].form != TypeForm::Parameter))
                return fail(at, "type.range-bounds", "Both range bounds must have the same integer type.");
            return result.table.wrap(inclusive ? TypeForm::InclusiveRange : TypeForm::Range, first);
        }

        enum struct ExpressionUse { Value, Consuming, Index, Discarded, Callee };

        inline bool childDiverges(FileID file, const ExprSyntax& syntax) {
            const auto diverges = [&](ExprID id) { return result.table[record(file, id).type].name == "^"; };
            if (const auto* call = std::get_if<CallExpr>(&syntax))
                return diverges(call->callee) || std::ranges::any_of(call->arguments.items, [&](const auto& arg) { return arg.value && diverges(*arg.value); });
            if (const auto* assign = std::get_if<AssignmentExpr>(&syntax)) return diverges(assign->left) || diverges(assign->right);
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax)) {
                if (diverges(binary->left)) return true;
                const auto op = interner.text(binary->operation);
                if (op == "&&" || op == "||") {
                    const auto constant = record(file, binary->left).constantBits;
                    if (!constant || (*constant != 0) != (op == "&&")) return false;
                }
                return diverges(binary->right);
            }
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) return diverges(prefix->operand);
            if (const auto* post = std::get_if<PostfixExpr>(&syntax)) return diverges(post->operand);
            if (const auto* member = std::get_if<MemberExpr>(&syntax)) return diverges(member->operand);
            if (const auto* subscript = std::get_if<IndexExpr>(&syntax)) return diverges(subscript->operand) || diverges(subscript->index);
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return diverges(cast->operand);
            if (const auto* compare = std::get_if<ComparisonExpr>(&syntax)) {
                const auto* a = std::get_if<ExprID>(&compare->left);
                const auto* b = std::get_if<ExprID>(&compare->right);
                return (a && diverges(*a)) || (b && diverges(*b));
            }
            if (const auto* range = std::get_if<RangeExpr>(&syntax)) return (range->first && diverges(*range->first)) || (range->last && diverges(*range->last));
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) return diverges(branch->head.condition);
            if (const auto* match = std::get_if<MatchExpr>(&syntax)) return diverges(match->scrutinee);
            if (const auto* init = std::get_if<InitializerExpr>(&syntax))
                return std::ranges::any_of(init->items, [&](const auto& item) { return item.value && diverges(*item.value); });
            return false;
        }

        inline ID expression(FileID file, ExprID id, ID expected = deferred, bool exact = false, ExpressionUse use = ExpressionUse::Value) {
            const auto at = ast(file).exprs[id.index].source;
            expected = result.table.valueType(expected);
            auto actual = expected == error || index.files.at(file)->hasError(at) ? error : infer(file, id, expected, use);
            if (actual != error && childDiverges(file, ast(file).exprs[id.index].syntax)) actual = result.table.primitive("^");
            const auto& shape = result.table[actual];
            if (use == ExpressionUse::Index && (shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange)) {
                if (!result.table.accepts(expected, shape.parts.front(), false))
                    actual = fail(at, "type.slice-bounds", "The range bounds must be implicitly convertible to usize.");
                expected = deferred;
            }
            return finish(file, id, actual, expected, exact);
        }

        inline ID finish(FileID file, ExprID id, ID actual, ID expected, bool exact) {
            const auto at = ast(file).exprs[id.index].source;
            expected = result.table.valueType(expected);
            actual = result.table.valueType(actual);
            if (result.table[actual].name != "^" && !result.table.accepts(expected, actual, exact))
                actual = fail(at, "type.mismatch", "Expected " + result.table.spelling(expected) + ", got " + result.table.spelling(actual) + ".");
            auto& checked = record(file, id);
            checked.type = actual;
            checked.expected = expected;
            checked.category = actual == deferred || actual == error ? ValueCategory::Unknown : category(file, id);
            checked.conversions.clear();
            if (expected != deferred && expected != inferred && actual != expected && actual != error && actual != deferred
                && result.table[actual].name != "^" && !result.table.matchesArray(expected, actual)) {
                const auto& to = result.table[expected];
                const auto& from = result.table[actual];
                const bool nullable = to.form == TypeForm::Nullable && from.form != TypeForm::Nullable;
                const auto base = nullable ? to.parts.front() : expected;
                if (base != actual) checked.conversions.push_back({to.form == TypeForm::Primitive ? "widen" : "removeMutability", base});
                if (nullable) checked.conversions.push_back({"nullable", expected});
            }
            if (actual == error) {
                checked.constantBits.reset();
                checked.stringSliceLength.reset();
            }
            return actual;
        }

        inline std::optional<ID> variant(FileID file, ExprID id, ID expected, const Arguments* args = nullptr) {
            const auto* entry = use(file, id);
            if (!entry || !entry->name) return {};
            const DeclarationRef* ref = nullptr;
            if (entry->target.kind == "variant") ref = identity(entry);
            else if (std::holds_alternative<NameExpr>(ast(file).exprs[id.index].syntax) && result.table[expected].declaration) {
                const auto it = index.members.find(*result.table[expected].declaration);
                if (it == index.members.end()) return {};
                const auto member = it->second.names.find(*entry->name);
                if (member == it->second.names.end() || member->second.kind != "variant") return {};
                if (entry->target.status == NameStatus::Error) return error;
                if (entry->target.status != NameStatus::None)
                    return fail(entry->range, "type.ambiguous-variant", "Use the full variant path to distinguish it from the visible binding.");
                ref = std::get_if<DeclarationRef>(&*member->second.identity);
            }
            if (!ref) return {};
            record(file, id).target = *ref;
            const auto& enumeration = std::get<EnumDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
            auto owner = declarationType({ref->file, ref->declaration});
            if (enumeration.parameters) {
                owner = expected;
                if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[id.index].syntax)) {
                    auto explicitType = typeArgument(file, path->base);
                    if (explicitType != deferred) owner = explicitType;
                }
                if ((owner == deferred || owner == inferred) && args && args->items.size() == 1 && args->items.front().value) {
                    const Site key{ref->file, ref->declaration.index};
                    const auto& variant = variantItem(*ref);
                    if (!typeParameters.contains(key) || !variant.payload) return deferred;
                    auto arg = *args->items.front().value;
                    if (literals(file).matches(arg)) return deferred;
                    auto actual = expression(file, arg, deferred, false, ExpressionUse::Consuming);
                    const auto& params = typeParameters.at(key);
                    std::vector<ID> values(params.parameters.size(), deferred);
                    if (params.match(result.table, type(ref->file, *variant.payload), actual, values, std::vector<bool>(values.size())) == GenericFunction::Match::Success &&
                        std::ranges::find(values, deferred) == values.end()) {
                        auto s = result.table[nominal(*ref, *enumeration.name)];
                        s.parts = std::move(values);
                        owner = result.table.intern(std::move(s));
                        instantiationSites.try_emplace(owner, ast(file).exprs[id.index].source);
                    }
                }
                if (!membersOf(owner) || result.table[owner].declaration != Site{ref->file, ref->declaration.index}) return deferred;
            }
            const auto& item = std::get<Variant>(enumeration.body.variants[ref->declarator]);
            if (item.payload) {
                if (!args && result.table[specializeType(owner, type(ref->file, *item.payload))].name == "void") return owner;
                if (!args || args->items.size() != 1 || !args->items[0].value || args->items[0].name || args->items[0].useDefault)
                    return fail(entry->range, "type.variant-payload", "Supply one positional payload for this variant.");
                if (expression(file, *args->items[0].value, specializeType(owner, type(ref->file, *item.payload)), false, ExpressionUse::Consuming) == error) return error;
            }
            else if (args) return fail(entry->range, "type.variant-payload", "Write a payload-free variant without parentheses.");
            return owner;
        }

        inline LiteralEvaluator literals(FileID file) { return {ast(file), interner, result, current, literalSubtrees.at(file)}; }

        inline bool integerType(ID id) const {
            const auto& shape = result.table[id];
            return shape.form == TypeForm::Primitive && TypeTable::width(shape.name) && !shape.name.starts_with('f');
        }

        inline ID rangeType(FileID file, const RangeExpr& range, ID bound) {
            const auto form = range.inclusive ? TypeForm::InclusiveRange : TypeForm::Range;
            auto constants = literals(file);
            if (bound == deferred && range.first && range.last && constants.matches(*range.first) && constants.matches(*range.last))
                return result.table.wrap(form, constants.commonBounds(*range.first, *range.last));
            const bool inferFirst = bound == deferred && range.first && constants.matches(*range.first) && range.last;
            ID first = deferred, last = deferred;
            if (range.first && !inferFirst) first = expression(file, *range.first, bound);
            if (range.last) last = expression(file, *range.last, bound == deferred && integerType(first) && constants.matches(*range.last) ? first : bound);
            if (inferFirst) first = expression(file, *range.first, last);
            if (first == error || last == error) return error;
            if ((range.first && first == deferred) || (range.last && last == deferred)) return deferred;
            for (auto item : {range.first, range.last}) {
                if (item && !integerType(record(file, *item).type))
                    return fail(ast(file).exprs[item->index].source, "type.range-bounds", "A range bound must have an integer type.");
            }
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

        inline const NameIndex::TypeMembers* membersOf(ID id) const {
            const auto& shape = result.table[id];
            if (!shape.declaration || shape.form != TypeForm::Nominal) return nullptr;
            const auto it = index.members.find(*shape.declaration);
            return it == index.members.end() ? nullptr : &it->second;
        }

        inline bool mayHaveTraitMembers(ID owner) {
            const auto* members = membersOf(owner);
            if (members) {
                if (!members->complete) return true;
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

        inline bool hasOperator(ID owner, std::string_view name, ID target = deferred) {
            const auto* members = membersOf(owner);
            if (!members) return false;
            for (auto block : members->blocks) {
                const auto& decl = ast(block.file).decls[block.declaration.index].syntax;
                const auto* record = std::get_if<TypeDecl>(&decl);
                const auto& children = record ? record->body.members : std::get<EnumDecl>(decl).body.members;
                for (auto child : children) {
                    if (const auto* wrapper = std::get_if<MemberDecl>(&ast(block.file).decls[child.index].syntax)) child = wrapper->declaration;
                    const auto* op = std::get_if<OperatorDecl>(&ast(block.file).decls[child.index].syntax);
                    if (!op) continue;
                    if (op->operation.conversion && target != deferred && type(block.file, *op->operation.conversion) == target) return true;
                    if (op->operation.spelling && interner.text(*op->operation.spelling) == name) return true;
                }
            }
            return false;
        }

        inline ID condition(FileID file, ExprID expr, ID actual) {
            if (actual == error || actual == deferred) return actual;
            const auto& shape = result.table[actual];
            if (shape.name == "^" || shape.name == "bool" || shape.form == TypeForm::Nullable) return result.table.primitive("bool");
            if (const auto* members = membersOf(actual)) {
                if (!members->conditions.empty()) {
                    record(file, expr).condition = members->conditions.front();
                    return result.table.primitive("bool");
                }
                if (!members->complete) return deferred;
            }
            return fail(ast(file).exprs[expr.index].source, "type.condition", "A condition requires bool or a value with a condition block.");
        }

        inline ID conversion(FileID file, ExprID id, const ConversionExpr& cast, ID expected) {
            auto target = type(file, cast.target);
            const auto at = ast(file).exprs[id.index].source;
            if (target == inferred) {
                if (expected == inferred || expected == deferred) return fail(at, "type.cast-target", "The context must determine the target of as auto.");
                target = expected;
            }
            if (result.table.inferredArray(target)) return fail(at, "type.array-length", "A cast target needs fixed array lengths.");
            if (result.table[target].form == TypeForm::Mutable)
                return fail(at, "type.cast-mutability", "Choose binding mutability in the declaration.");
            const auto source = expression(file, cast.operand, literals(file).matches(cast.operand) ? target : deferred);
            if (source == error || target == error) return error;
            if (source == deferred || target == deferred) return deferred;
            if (result.table[source].name == "^") return source;
            const auto& from = result.table[source];
            const auto& to = result.table[target];
            if (source == target && !literals(file).matches(cast.operand))
                result.diagnostics.push_back({"type.redundant-cast", "This value already has the target type.", at, {}, DiagnosticSeverity::Warning});
            if (result.table.sameShape(source, target)) {
                record(file, id).constantBits = record(file, cast.operand).constantBits;
                return target;
            }
            if (TypeTable::width(from.name) && TypeTable::width(to.name)) {
                if (const auto bits = record(file, cast.operand).constantBits) {
                    const IntegerValue src{TypeTable::width(from.name), from.name.starts_with('i')};
                    const IntegerValue dst{TypeTable::width(to.name), to.name.starts_with('i')};
                    auto& converted = record(file, id).constantBits;
                    if (from.name.starts_with('f')) {
                        const double value = src.width == 32 ? std::bit_cast<float>(static_cast<std::uint32_t>(*bits)) : std::bit_cast<double>(*bits);
                        if (!to.name.starts_with('f')) converted = dst.fromFloat(value);
                        else if (dst.width == 32) converted = std::bit_cast<std::uint32_t>(static_cast<float>(value));
                        else converted = std::bit_cast<std::uint64_t>(value);
                    }
                    else if (!to.name.starts_with('f')) converted = src.extend(*bits) & dst.mask();
                    else if (dst.width == 32) converted = std::bit_cast<std::uint32_t>(src.toFloat<float>(*bits));
                    else converted = std::bit_cast<std::uint64_t>(src.toFloat<double>(*bits));
                }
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
            if (a && b && from.form == to.form && (*a == unit || *b == unit)) return target;
            if (from.form == TypeForm::Closure && to.form == TypeForm::Function && from.parts == to.parts && from.transfers == to.transfers) return target;
            if ((membersOf(source) && !membersOf(source)->complete) || hasOperator(source, {}, target)) return deferred;
            return fail(at, "type.cast", "Cannot convert " + result.table.spelling(source) + " to " + result.table.spelling(target) + " with as.");
        }

        inline bool zeroSize(ID id, std::set<ID>& visiting) {
            const auto& shape = result.table[result.table.valueType(id)];
            if (shape.name == "void") return true;
            if (shape.form == TypeForm::Array) return shape.length == 0 || zeroSize(shape.parts.front(), visiting);
            const auto* members = membersOf(id);
            if (!members || !members->complete || members->enumeration || !visiting.insert(id).second) return false;
            const bool empty = std::ranges::all_of(members->fields, [&](auto field) { return zeroSize(declarationType(field), visiting); });
            visiting.erase(id);
            return empty;
        }

        inline ID pointerAccess(ID pointer, SourceRange at) {
            if (result.table[pointer].form == TypeForm::Nullable)
                return fail(at, "type.nullable-pointer", "Unwrap the nullable pointer before accessing its elements.");
            const auto element = result.table[pointer].parts.front();
            std::set<ID> visiting;
            return zeroSize(element, visiting) ? fail(at, "type.pointer-size", "Pointer arithmetic needs a nonzero element size.") : element;
        }

        inline bool pointerOffset(FileID file, ExprID id, ID value) {
            const auto& name = result.table[value].name;
            const auto target = result.table.primitive(name.starts_with('i') ? "isize" : "usize");
            if (value == target) return true;
            if (TypeTable::width(name) > TypeTable::width(result.table[target].name)) {
                fail(ast(file).exprs[id.index].source, "type.pointer-offset", "The integer offset exceeds the pointer width.");
                return false;
            }
            auto& checked = record(file, id);
            checked.conversions.push_back({"widen", target});
            return true;
        }

        inline ID foldedBinary(FileID file, ExprID id, ExprID lhs, ExprID rhs, std::string_view op, ID value) {
            const auto& left = record(file, lhs);
            const auto& right = record(file, rhs);
            if (!integerType(value) || !left.constantBits || !right.constantBits) return value;
            const auto integer = [&](ID type) {
                const auto& name = result.table[type].name;
                return IntegerValue{TypeTable::width(name), name.starts_with('i')};
            };
            const auto bits = integer(value).apply(op, integer(left.type).extend(*left.constantBits),
                integer(right.type).extend(*right.constantBits), wrapping);
            if (!bits) return fail(ast(file).exprs[id.index].source, "type.integer-operation", "This constant integer operation exceeds its range or divides by zero.");
            record(file, id).constantBits = bits;
            return value;
        }

        inline ID binaryType(FileID file, ExprID id, ExprID lhs, ExprID rhs, std::string_view op, std::optional<ID> placeType = {}) {
            if (op == "&&" || op == "||") {
                auto left = condition(file, lhs, expression(file, lhs));
                auto right = condition(file, rhs, expression(file, rhs));
                if (left == error || right == error) return error;
                const auto a = record(file, lhs).constantBits, b = record(file, rhs).constantBits;
                if (a && (op == "&&" ? !*a : *a)) record(file, id).constantBits = *a != 0;
                else if (a && b) record(file, id).constantBits = *b != 0;
                return result.table.primitive("bool");
            }
            const bool leftLiteral = !placeType && literals(file).matches(lhs);
            const bool rightLiteral = literals(file).matches(rhs);
            auto left = placeType ? *placeType : leftLiteral ? deferred : expression(file, lhs);
            auto right = rightLiteral ? deferred : expression(file, rhs);
            if (left == error || right == error) return error;
            if (result.table[left].name == "^" || result.table[right].name == "^") return result.table.primitive("^");
            const auto known = leftLiteral ? right : left;
            const auto pointerLike = [&](ID value) {
                const auto& shape = result.table[value];
                return shape.form == TypeForm::Pointer || (shape.form == TypeForm::Nullable && result.table[shape.parts.front()].form == TypeForm::Pointer);
            };
            if ((pointerLike(left) || pointerLike(right)) && (op == "+" || op == "-")) {
                if (leftLiteral) left = expression(file, lhs);
                if (rightLiteral) right = expression(file, rhs);
                const auto ptr = pointerLike(left) ? left : right;
                if (pointerAccess(ptr, ast(file).exprs[lhs.index].source) == error) return error;
                if (left == right && op == "-") return result.table.primitive("isize");
                auto offset = pointerLike(left) ? right : left;
                if (integerType(offset) && (pointerLike(left) || op == "+")) {
                    const auto offsetID = pointerLike(left) ? rhs : lhs;
                    if (!pointerOffset(file, offsetID, offset)) return error;
                    return ptr;
                }
                if (offset == deferred || offset == error) return offset;
                return fail(ast(file).exprs[rhs.index].source, "type.pointer-offset", "Use an integer offset or subtract pointers of the same type.");
            }
            if (known == deferred) return deferred;
            if (result.table[known].form != TypeForm::Primitive || !TypeTable::width(result.table[known].name)) {
                if (result.table[known].form == TypeForm::Parameter || hasOperator(known, op) || mayHaveTraitMembers(known)
                    || (right != deferred && (hasOperator(right, op) || mayHaveTraitMembers(right)))) return deferred;
                return fail(ast(file).exprs[id.index].source, "type.binary-operator", "These operands do not support this operator.");
            }
            if (op == "<<" || op == ">>") {
                if (leftLiteral) left = expression(file, lhs, known);
                if (result.table[left].name.starts_with('f')) return fail(ast(file).exprs[lhs.index].source, "type.literal-integer", "The shifted operand must be an integer.");
                if (rightLiteral) right = expression(file, rhs, result.table.primitive("u" + std::to_string(TypeTable::width(result.table[left].name))));
                if (left == error || right == error) return error;
                if (right == deferred) return deferred;
                if (!result.table[right].name.starts_with('u')) return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "A typed shift count must be unsigned.");
                const auto count = record(file, rhs).constantBits;
                if (!wrapping && count && *count >= TypeTable::width(result.table[left].name))
                    return fail(ast(file).exprs[rhs.index].source, "type.literal-shift", "The shift count must be smaller than the operand width.");
                return foldedBinary(file, id, lhs, rhs, op, left);
            }
            if (op != "+" && op != "-" && op != "*" && op != "/" && op != "%" && op != "&" && op != "|" && op != "^") return deferred;
            if (leftLiteral) left = expression(file, lhs, known);
            if (rightLiteral) right = expression(file, rhs, known);
            if (left == error || right == error) return error;
            if (left == deferred || right == deferred) return deferred;
            if (result.table[right].form != TypeForm::Primitive || !TypeTable::width(result.table[right].name)) {
                if (result.table[right].form == TypeForm::Parameter || mayHaveTraitMembers(right) || hasOperator(right, op)) return deferred;
                return fail(ast(file).exprs[rhs.index].source, "type.binary-operator", "The right operand must be numeric.");
            }
            if ((op == "%" || op == "&" || op == "|" || op == "^") && (result.table[left].name.starts_with('f') || result.table[right].name.starts_with('f')))
                return fail(ast(file).exprs[rhs.index].source, "type.literal-integer", "This operator requires integer operands.");
            if (result.table.accepts(left, right, false)) {
                finish(file, rhs, right, left, false);
                return foldedBinary(file, id, lhs, rhs, op, left);
            }
            if (result.table.accepts(right, left, false)) {
                finish(file, lhs, left, right, false);
                return foldedBinary(file, id, lhs, rhs, op, right);
            }
            return fail(ast(file).exprs[rhs.index].source, "type.mismatch", "These numeric operands have no common type.");
        }

        inline bool mutableStorage(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index];
            if (category(file, id) == ValueCategory::Prvalue) return true;
            if (const auto* member = std::get_if<MemberExpr>(&node.syntax); member && !member->dereference) return mutableStorage(file, member->operand);
            if (const auto* name = use(file, id)) {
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
            if (!member.member.name || owner == deferred) return deferred;
            const auto& name = *member.member.name;
            auto& checked = record(file, id);
            if (member.dereference) {
                if (result.table[owner].form != TypeForm::Pointer) return fail(name.at.source, "type.member-pointer", "The arrow requires a non-nullable pointer.");
                owner = result.table.valueType(result.table[owner].parts.front());
            }
            const auto& shape = result.table[owner];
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
            if (!members) {
                if (shape.form == TypeForm::Parameter || mayHaveTraitMembers(owner)) return deferred;
                return fail(name.at.source, "type.unknown-member", "This type does not declare the requested member.");
            }
            const auto it = members->names.find(name.symbol);
            if (it == members->names.end()) {
                if (mayHaveTraitMembers(owner)) return deferred;
                return fail(name.at.source, "type.unknown-member", "This type does not declare the requested member.");
            }
            const auto* ref = identityOf(it->second);
            if (!ref) return deferred;
            checked.target = *ref;
            if (it->second.kind == "variant") {
                if (enumTag(*members) != result.table.primitive("void")) return fail(name.at.source, "type.payload-access", "Only an untagged enum exposes its payload as a member.");
                const auto& decl = std::get<EnumDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                const auto& item = std::get<Variant>(decl.body.variants[ref->declarator]);
                return item.payload ? type(ref->file, *item.payload) : error;
            }
            if (!members->fieldVisible(name.symbol, name.at.source, interner)) return fail(name.at.source, "type.private-field", "This member is private here.");
            if (it->second.kind == "method") {
                const auto& fn = std::get<FunctionDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                if (fn.parameters.items.empty() || !fn.parameters.items.front().receiver)
                    return fail(name.at.source, "type.static-receiver", "Call a static member through its type path.");
                const auto& self = fn.parameters.items.front();
                checked.receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            if (it->second.kind == "method" && !shape.parts.empty()) {
                const auto& fn = std::get<FunctionDecl>(ast(ref->file).decls[ref->declaration.index].syntax);
                if (fn.comptimeParameters) return deferred;
                return specializeType(owner, signature(ref->file, fn.result, fn.parameters, TypeForm::Closure, owner));
            }
            return specializeType(owner, declarationType(*ref));
        }

        static inline SourceRange closing(SourceRange at) {
            if (at.end > at.begin) at.begin = at.end - 1;
            return at;
        }

        inline const FieldBinding& fieldBinding(DeclarationRef ref) const {
            return std::get<FieldDecl>(ast(ref.file).decls[ref.declaration.index].syntax).fields[ref.declarator];
        }

        inline ID initializer(FileID file, SourceRange at, const InitializerExpr& init, ID expected) {
            if (init.hole || expected == error) return expected;
            const auto& shape = result.table[expected];
            const auto* members = membersOf(expected);
            if (members && !members->complete && shape.parts.empty()) return expected;
            if (members && members->enumeration) {
                if (init.named && init.items.empty() && enumTag(*members) == result.table.primitive("void")) return expected;
                return fail(at, "type.enum-initializer", "Construct an enum with one of its variants.");
            }
            if (!members && shape.form != TypeForm::Array) {
                if (expected == deferred || shape.form == TypeForm::Parameter) return deferred;
                return fail(at, "type.initializer", "An initializer list requires a known compound or array type.");
            }
            if (init.named && !members) return fail(at, "type.array-initializer", "Use a positional initializer for an array.");
            if (!init.named && members && !members->positional)
                return fail(at, "type.positional-initializer", "This type requires named field initializers.");
            std::set<Site> supplied;
            std::vector<std::uint64_t> counts;
            std::uint64_t explicitCount = 0;
            std::optional<std::uint64_t> capacity = members ? std::optional<std::uint64_t>{members->fields.size()} : shape.length;
            for (const auto& item : init.items) {
                if (item.expansion) return deferred;
                std::uint64_t count = item.spread ? 0 : 1;
                if (item.repeat) {
                    if (expression(file, *item.repeat, result.table.primitive("usize")) == error) return error;
                    const auto value = record(file, *item.repeat).constantBits;
                    if (!value) return fail(item.at.source, "type.repeat-count", "A repetition count must be compile-time known.");
                    if (!*value) return fail(item.at.source, "type.repeat-count", "A repetition count must be positive.");
                    count = *value;
                }
                if (count > UINT64_MAX - explicitCount) return fail(item.at.source, "type.repeat-count", "The element count does not fit in usize.");
                counts.push_back(count);
                explicitCount += count;
            }
            std::uint64_t position = 0;
            bool expanded = false, bad = false;
            for (std::size_t i = 0; i < init.items.size(); ++i) {
                const auto& item = init.items[i];
                if (item.spread && item.value) {
                    const auto source = expression(file, *item.value, expected);
                    bad |= source == error;
                    if (!init.named) {
                        if (expanded) return fail(item.at.source, "type.positional-expansion", "Only one expansion can fill a positional initializer.");
                        if (!capacity) capacity = result.table[source].length;
                        if (capacity) {
                            if (*capacity < explicitCount) return fail(item.at.source, "type.initializer-count", "The explicit elements exceed the available positions.");
                            position += *capacity - explicitCount;
                        }
                    }
                    expanded = true;
                    continue;
                }
                const auto count = counts[i];
                ID element = members ? deferred : shape.parts.front();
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
                        }
                        const auto& binding = fieldBinding(ref);
                        if (!binding.name) continue;
                        if (!members->fieldVisible(binding.name->symbol, at, interner))
                            return fail(item.at.source, "type.private-field", "This field is private here.");
                        if (!supplied.emplace(ref.file, binding.name->at.source.begin).second)
                            return fail(item.at.source, "type.duplicate-field", "This field already has an initializer.");
                        const auto fieldType = specializeType(expected, declarationType(ref));
                        if (n && fieldType != element) return fail(item.at.source, "type.repeat-type", "Repeated fields must have the same type.");
                        element = fieldType;
                        if (item.useDefault && !binding.initializer)
                            return fail(item.at.source, "type.field-default", "This field has no default value.");
                    }
                }
                if (item.value && expression(file, *item.value, element) == error) bad = true;
                position += count;
            }
            if (!members) {
                if (shape.length && position != *shape.length) return fail(closing(at), "type.initializer-count", "The initializer must fill every array element.");
                return bad ? error : result.table.wrap(TypeForm::Array, shape.parts.front(), position);
            }
            for (auto ref : members->fields) {
                const auto& binding = fieldBinding(ref);
                if (!binding.name || supplied.contains({ref.file, binding.name->at.source.begin}) || result.table[specializeType(expected, declarationType(ref))].name == "void") continue;
                if (expanded && !members->fieldVisible(binding.name->symbol, at, interner))
                    return fail(at, "type.private-field", "Expanding this value would read a private field.");
                if (!expanded && !binding.initializer)
                    return fail(closing(at), "type.missing-field", "The required field '" + std::string(interner.text(binding.name->symbol)) + "' has no initializer.");
            }
            return bad ? error : expected;
        }

        inline ID equalityType(ID value, std::set<ID>& visiting) {
            const auto boolean = result.table.primitive("bool");
            value = result.table.valueType(value);
            const auto& shape = result.table[value];
            if (TypeTable::width(shape.name) || shape.name == "bool" || shape.form == TypeForm::Pointer || shape.form == TypeForm::Nullable
                || shape.form == TypeForm::Function || shape.form == TypeForm::Closure) return boolean;
            if (shape.form == TypeForm::Array) {
                const auto& element = result.table[shape.parts.front()];
                return TypeTable::width(element.name) || element.name == "bool" ? boolean : error;
            }
            if (value == deferred || shape.form == TypeForm::Parameter || hasOperator(value, "==") || mayHaveTraitMembers(value)) return deferred;
            const auto* members = membersOf(value);
            if (!members || !members->enumeration || result.table[enumTag(*members)].name == "void") return error;
            if (!visiting.insert(value).second) return deferred;
            ID answer = boolean;
            for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                const auto ref = *identityOf(target);
                if (const auto payload = variantItem(ref).payload) {
                    const auto supports = equalityType(type(ref.file, *payload), visiting);
                    if (supports != boolean) answer = supports;
                    if (answer == error) break;
                }
            }
            visiting.erase(value);
            return answer;
        }

        inline bool namesType(FileID file, ExprID expr) const {
            const auto* target = use(file, expr);
            return target && (target->target.kind == "TypeDecl" || target->target.kind == "EnumDecl" || target->target.kind == "AliasDecl"
                || target->target.kind == "CKeywordType"
                || target->target.kind == "TraitDecl" || target->target.kind == "comptime-parameter" || target->target.kind == "reflection"
                || (target->target.status == NameStatus::Builtin && target->name && detail::isPrimitiveTypeName(interner.text(*target->name))));
        }
        inline ID comparison(FileID file, ExprID id, const ComparisonExpr& test) {
            const auto boolean = result.table.primitive("bool");
            const auto* left = std::get_if<ExprID>(&test.left);
            const auto* right = std::get_if<ExprID>(&test.right);
            const auto typeComparison = [&] {
                const auto a = typeArgument(file, test.left), b = typeArgument(file, test.right);
                auto& checked = record(file, id);
                checked.builtin = "type-comparison";
                if (a.index > inferred.index && b.index > inferred.index)
                    checked.constantBits = (a == b) == (interner.text(test.operation) == "==");
                return boolean;
            };
            if (!left || !right) return typeComparison();
            if (namesType(file, *left) || namesType(file, *right)) return typeComparison();
            const auto op = interner.text(test.operation);
            const bool equality = op == "==" || op == "!=";
            auto constants = literals(file);
            if (constants.matches(*left) && constants.matches(*right)) return constants.compare(id, *left, *right, op);
            const auto contextual = [&](ExprID expr) {
                const auto* literal = std::get_if<LiteralExpr>(&ast(file).exprs[ungroup(file, expr).index].syntax);
                return constants.matches(expr) || (literal && interner.text(literal->spelling) == "void");
            };
            ID a = deferred, b = deferred;
            if (contextual(*left)) {
                b = expression(file, *right);
                a = expression(file, *left, b);
            }
            else {
                a = expression(file, *left);
                b = expression(file, *right, contextual(*right) ? a : deferred);
            }
            if (a == error || b == error) return error;
            if (a == deferred || b == deferred) return deferred;
            const auto& x = result.table[a];
            const auto& y = result.table[b];
            if (x.name == "^" || y.name == "^") return result.table.primitive("^");
            if (TypeTable::width(x.name) && TypeTable::width(y.name)) {
                if (result.table.accepts(a, b, false)) { finish(file, *right, b, a, false); return boolean; }
                if (result.table.accepts(b, a, false)) { finish(file, *left, a, b, false); return boolean; }
            }
            if (equality && x.form == TypeForm::Array && y.form == TypeForm::Array && x.parts == y.parts
                && result.table[x.parts.front()].form == TypeForm::Primitive) return boolean;
            if (equality && a == b) {
                if (x.name == "bool" || x.form == TypeForm::Function || x.form == TypeForm::Closure) return boolean;
                if (const auto* members = membersOf(a); members && members->enumeration) {
                    if (enumTag(*members) != result.table.primitive("void")) {
                        std::set<ID> visiting;
                        const auto supports = equalityType(a, visiting);
                        return supports == error ? fail(ast(file).exprs[id.index].source, "type.comparison", "Each enum payload must support equality.") : supports;
                    }
                    return fail(ast(file).exprs[id.index].source, "type.untagged-equality", "An untagged enum has no equality operator.");
                }
            }
            if (equality && (x.form == TypeForm::Pointer || x.form == TypeForm::Nullable || y.form == TypeForm::Pointer || y.form == TypeForm::Nullable)) {
                if (result.table.accepts(a, b, false)) { finish(file, *right, b, a, false); return boolean; }
                if (result.table.accepts(b, a, false)) { finish(file, *left, a, b, false); return boolean; }
            }
            const auto overload = [&](std::string_view name) { return hasOperator(a, name) || hasOperator(b, name); };
            if (x.form == TypeForm::Parameter || y.form == TypeForm::Parameter || mayHaveTraitMembers(a) || mayHaveTraitMembers(b)
                || overload(op) || (op == "!=" && overload("=="))
                || ((op == "<=" || op == ">=") && overload(op.substr(0, 1)) && overload("=="))) return deferred;
            return fail(ast(file).exprs[id.index].source, "type.comparison", "These operands do not support this comparison.");
        }

        inline ID iteratorType(FileID file, ExprID operand, ID source, bool mutableItem) {
            const auto& shape = result.table[source];
            if (shape.form == TypeForm::Iterator || source == error || source == deferred || shape.name == "^") return source;
            if (const auto* members = membersOf(source)) {
                const auto* post = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, operand).index].syntax);
                const bool mut = (post && interner.text(post->operation) == "!") || (mutableItem && category(file, operand) == ValueCategory::Prvalue);
                for (auto ref : members->blocks) {
                    const auto* record = std::get_if<TypeDecl>(&ast(ref.file).decls[ref.declaration.index].syntax);
                    if (!record) continue;
                    for (auto id : record->body.members) {
                        if (const auto* m = std::get_if<MemberDecl>(&ast(ref.file).decls[id.index].syntax)) id = m->declaration;
                        const auto* op = std::get_if<OperatorDecl>(&ast(ref.file).decls[id.index].syntax);
                        if (!op || !op->result || !op->operation.spelling || interner.text(*op->operation.spelling) != (mut ? "in!" : "in")) continue;
                        return specializeType(source, type(ref.file, *op->result));
                    }
                }
            }
            if (shape.form != TypeForm::Range && shape.form != TypeForm::InclusiveRange
                && shape.form != TypeForm::Array && shape.form != TypeForm::Slice) {
                if (shape.form == TypeForm::Nominal || shape.form == TypeForm::Parameter) return deferred;
                return fail(ast(file).exprs[operand.index].source, "type.iterable", "This value does not provide an iterator.");
            }
            auto element = shape.parts.front();
            const auto* marker = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, operand).index].syntax);
            if (shape.form != TypeForm::Slice && ((marker && interner.text(marker->operation) == "!")
                || (mutableItem && category(file, operand) == ValueCategory::Prvalue))) element = result.table.wrap(TypeForm::Mutable, element);
            const auto pointer = result.table.wrap(TypeForm::Pointer, element);
            return result.table.intern({TypeForm::Iterator, {}, {pointer, result.table.primitive("void")}});
        }

        inline ID infer(FileID file, ExprID id, ID expected, ExpressionUse context) {
            const auto& node = ast(file).exprs[id.index];
            const auto& syntax = node.syntax;
            if (std::holds_alternative<ErrorExpr>(syntax)) return error;
            auto constants = literals(file);
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) {
                const auto token = interner.text(literal->spelling);
                const auto kind = literal->tokenKind;
                if (kind == TokenKind::Integer || kind == TokenKind::Float)
                    return constants.number(id, expected, NumericLiteral(token, kind == TokenKind::Float).suffix);
                if (kind == TokenKind::String || kind == TokenKind::Character)
                    return LiteralTyper{result.table, result.diagnostics, node.source, record(file, id)}.quoted(token, kind == TokenKind::Character, expected);
                if (token == "void") {
                    if (result.table[expected].form == TypeForm::Nullable) return expected;
                    if (expected == deferred) return deferred;
                    return fail(node.source, "type.null-context", "The null value requires a nullable pointer or closure type.");
                }
                if (token == "true" || token == "false") record(file, id).constantBits = token == "true";
                return resolved(use(file, id), false, expected);
            }
            if (constants.matches(id)) return constants.number(id, expected);
            if (std::holds_alternative<NameExpr>(syntax) || std::holds_alternative<PathExpr>(syntax)) {
                if (auto query = dupQuery(file, id)) {
                    const auto target = typeArgument(file, query->first);
                    if (target == deferred) {
                        if (const auto* e = std::get_if<ExprID>(&query->first)) {
                            const auto* ref = identity(use(file, *e));
                            if (ref && typeParameters.contains({ref->file, ref->declaration.index}) && !typeArguments(file, *e))
                                return fail(node.source, "own.dup-type", "Use a concrete instantiation for this dup query.");
                        }
                        return deferred;
                    }
                    if (target == error) return error;
                    record(file, id).constantBits = duplication(target) == (query->second ? DupMode::Implicit : DupMode::Disabled);
                    return result.table.primitive("bool");
                }
                if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name && !identity(use(file, id))) {
                    if (const auto* base = std::get_if<ExprID>(&path->base)) {
                        const auto* baseName = use(file, *base);
                        if ((baseName && baseName->target.status == NameStatus::Local && baseName->target.kind != "comptime-parameter" && baseName->target.kind != "alias")
                            || std::holds_alternative<GroupExpr>(ast(file).exprs[base->index].syntax)) {
                            auto receiver = expression(file, *base);
                            if (result.table[receiver].form == TypeForm::Pointer)
                                return fail(path->segment.name->at.source, "type.pointer-member", "Reach the member through the pointee type.");
                            if (const auto* members = membersOf(receiver)) {
                                const auto found = members->names.find(path->segment.name->symbol);
                                if (found != members->names.end() && found->second.kind == "method") {
                                    const auto ref = *identityOf(found->second);
                                    if (!members->fieldVisible(path->segment.name->symbol, node.source, interner)) return fail(node.source, "type.private-field", "This member is private here.");
                                    record(file, id).target = ref;
                                    return declarationType(ref);
                                }
                            }
                        }
                    }
                }
                if (const auto* args = typeArguments(file, id)) {
                    const auto* name = use(file, id);
                    if (name && name->target.kind == "CKeywordType") return appliedType(file, name, *args);
                    return deferred;
                }
                if (const auto* name = std::get_if<NameExpr>(&syntax); name && name->name) {
                    auto word = interner.text(name->name->symbol);
                    if (word == "true" || word == "false") record(file, id).constantBits = word == "true";
                }
                if (auto constructed = variant(file, id, expected)) return *constructed;
                if (const auto* path = std::get_if<PathExpr>(&syntax); path && path->segment.name) {
                    if (const auto* base = std::get_if<ExprID>(&path->base)) {
                        const auto* name = std::get_if<NameExpr>(&ast(file).exprs[base->index].syntax);
                        if (name && name->compiler) return fail(node.source, "type.compiler-item", "The compiler does not provide this item.");
                    }
                }
                if (const auto* entry = use(file, id); entry && entry->target.binding) {
                    const auto at = *entry->target.binding;
                    const auto it = constantsByBinding.find({current && current->contains(at) ? current : nullptr, {at.file, at.begin}});
                    if (it != constantsByBinding.end()) record(file, id).constantBits = it->second;
                }
                if (const auto* ref = identity(use(file, id))) {
                    record(file, id).target = *ref;
                    const auto* fn = std::get_if<FunctionDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
                    if (fn && fn->contracts && context != ExpressionUse::Callee)
                        return fail(node.source, "own.contract-callable", "A function with a partial void contract must be called directly.");
                    if (const auto found = owners.find({ref->file, ref->declaration.index}); found != owners.end()) {
                        const auto& members = index.members.at(found->second);
                        const auto* entry = use(file, id);
                        if (entry && entry->name && !members.fieldVisible(*entry->name, node.source, interner))
                            return fail(node.source, "type.private-field", "This member is private here.");
                    }
                    if (const auto* vars = std::get_if<VariableDecl>(&ast(ref->file).decls[ref->declaration.index].syntax);
                        vars && result.table[declarationType(*ref)].form != TypeForm::Mutable)
                        record(file, id).constantBits = record(ref->file, vars->declarators[ref->declarator].initializer).constantBits;
                }
                return resolved(use(file, id), false, expected);
            }
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) {
                const auto value = expression(file, group->expression, expected, false, context);
                record(file, id).constantBits = record(file, group->expression).constantBits;
                return value;
            }
            if (const auto* call = std::get_if<CallExpr>(&syntax)) return callType(file, id, *call, expected);
            if (const auto* lambda = std::get_if<LambdaExpr>(&syntax)) {
                auto callable = signature(file, lambda->result, lambda->parameters, TypeForm::Closure);
                if (callable == error || callable == deferred) return callable;
                if (!lambda->captures.items.empty()) {
                    auto shape = result.table[callable];
                    for (const auto& capture : lambda->captures.items) {
                        auto declared = capture.type ? type(file, *capture.type) : inferred;
                        auto value = deferred;
                        if (capture.initializer) value = expression(file, *capture.initializer, result.table.valueType(declared));
                        else if (capture.name) {
                            const auto& uses = names.at(file).uses;
                            auto it = std::ranges::find_if(uses, [&](const auto& u) { return u.node == ASTRef{id} && u.range.begin == capture.name->at.source.begin; });
                            if (it != uses.end()) value = resolved(&*it, false, deferred);
                        }
                        if (result.table.valueType(declared) == inferred) declared = result.table[declared].form == TypeForm::Mutable ?
                            result.table.wrap(TypeForm::Mutable, result.table.valueType(value)) : result.table.valueType(value);
                        shape.captures.push_back(declared);
                        bind(capture.name, declared);
                    }
                    callable = result.table.intern(std::move(shape));
                }
                const auto& parts = result.table[callable].parts;
                for (std::size_t i = 0; i < lambda->parameters.items.size(); ++i) {
                    const auto& param = lambda->parameters.items[i];
                    auto bindingType = parts[i + 1];
                    if (param.transfer && param.type) bindingType = type(file, *param.type);
                    bind(param.name, bindingType);
                    for (auto value : param.defaults) checkParameterDefault(file, value, parts[i + 1]);
                }
                const auto saved = std::exchange(wrapping, false);
                const auto savedReturn = std::exchange(returnType, parts.front());
                auto savedControls = std::exchange(controls, {});
                if (const auto* block = std::get_if<StmtID>(&lambda->body)) statement(file, *block, parts.front());
                else expression(file, std::get<ExprID>(lambda->body), parts.front());
                wrapping = saved;
                controls = std::move(savedControls);
                returnType = savedReturn;
                return callable;
            }
            if (const auto* iteration = std::get_if<IterationExpr>(&syntax)) {
                const auto& wanted = result.table[expected];
                const bool mutableItem = wanted.form == TypeForm::Iterator && result.table[wanted.parts.front()].form == TypeForm::Pointer
                    && result.table[result.table[wanted.parts.front()].parts.front()].form == TypeForm::Mutable;
                return iteratorType(file, iteration->operand, expression(file, iteration->operand), mutableItem);
            }
            if (const auto* binary = std::get_if<BinaryExpr>(&syntax))
                return binaryType(file, id, binary->left, binary->right, interner.text(binary->operation));
            if (const auto* range = std::get_if<RangeExpr>(&syntax)) {
                const auto& shape = result.table[expected];
                const bool contextual = shape.form == TypeForm::Range || shape.form == TypeForm::InclusiveRange;
                const auto bound = context == ExpressionUse::Index ? expected : contextual ? shape.parts.front() : deferred;
                return rangeType(file, *range, bound);
            }
            if (const auto* subscript = std::get_if<IndexExpr>(&syntax)) {
                const auto container = expression(file, subscript->operand);
                const auto& shape = result.table[container];
                if (container == error) return error;
                if (shape.form == TypeForm::Nullable) return fail(node.source, "type.nullable-pointer", "Unwrap the nullable pointer before indexing.");
                if (shape.form != TypeForm::Array && shape.form != TypeForm::Slice && shape.form != TypeForm::Pointer) {
                    if (shape.name == "^") return container;
                    if (container == deferred || shape.form == TypeForm::Parameter || shape.form == TypeForm::Nominal) return deferred;
                    return fail(node.source, "type.index", "This value cannot be indexed or sliced.");
                }
                const bool pointer = shape.form == TypeForm::Pointer;
                if (pointer && pointerAccess(container, node.source) == error) return error;
                const auto offset = pointer ? deferred : result.table.primitive("usize");
                const auto key = expression(file, subscript->index, offset, false, ExpressionUse::Index);
                if (key == error) return error;
                const auto form = result.table[key].form;
                auto element = shape.parts.front();
                if (subscript->slice || form == TypeForm::Range || form == TypeForm::InclusiveRange) {
                    if (const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[ungroup(file, subscript->index).index].syntax)) {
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
                            return fail(node.source, "type.slice-range", "The exclusive upper bound would overflow usize.");
                        if (!pointer && end && ((shape.length && (*end > *shape.length || (range->inclusive && *end == *shape.length)))
                            || (start && *start > *end && (!range->inclusive || *start - *end > 1))))
                            return fail(node.source, "type.slice-range", "These constant slice bounds are out of range.");
                    }
                    if (shape.form == TypeForm::Array && result.table[expected].form == TypeForm::Slice
                        && result.table[result.table[expected].parts.front()].form == TypeForm::Mutable && mutableStorage(file, subscript->operand))
                        element = result.table.wrap(TypeForm::Mutable, element);
                    return result.table.wrap(TypeForm::Slice, element);
                }
                if (key == deferred) return deferred;
                if (!integerType(key)) return fail(node.source, "type.index", "An index must be an integer.");
                if (pointer && !pointerOffset(file, subscript->index, key)) return error;
                const auto value = record(file, subscript->index).constantBits;
                if (shape.length && value && *value >= *shape.length) return fail(node.source, "type.index-bounds", "The index exceeds the array bounds.");
                return element;
            }
            if (const auto* member = std::get_if<MemberExpr>(&syntax))
                return memberType(file, id, expression(file, member->operand), *member);
            if (const auto* postfix = std::get_if<PostfixExpr>(&syntax)) {
                const auto value = expression(file, postfix->operand);
                if (value == error || value == deferred) return value;
                const auto op = interner.text(postfix->operation);
                if (op == "!") {
                    if (category(file, postfix->operand) == ValueCategory::Prvalue)
                        return fail(node.source, "type.prvalue-marker", "A prvalue already grants mutable access.");
                    return value;
                }
                const auto& shape = result.table[value];
                if (op == "??") return shape.form == TypeForm::Nullable ? shape.parts.front() : fail(node.source, "type.null-unwrap", "Only nullable values can be unwrapped with ??.");
                if (op == "++" || op == "--") {
                    if (shape.form == TypeForm::Nominal) return deferred;
                    if (!TypeTable::width(shape.name) || category(file, postfix->operand) != ValueCategory::Place)
                        return fail(node.source, "type.increment", "Increment and decrement require a numeric place.");
                    return result.table.primitive("void");
                }
                return deferred;
            }
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) {
                const auto op = interner.text(prefix->operation);
                if (op == "dup") return expression(file, prefix->operand, expected);
                if (op == "&") {
                    auto value = expression(file, prefix->operand);
                    if (value != error && value != deferred && category(file, prefix->operand) != ValueCategory::Place)
                        return fail(node.source, "type.address-place", "Taking an address requires a place.");
                    const auto* post = std::get_if<PostfixExpr>(&ast(file).exprs[ungroup(file, prefix->operand).index].syntax);
                    if (post && interner.text(post->operation) == "!") value = result.table.wrap(TypeForm::Mutable, value);
                    return result.table.wrap(TypeForm::Pointer, value);
                }
                if (op == "*") {
                    const auto pointer = expression(file, prefix->operand);
                    if (pointer == error || result.table[pointer].name == "^") return pointer;
                    const auto& shape = result.table[pointer];
                    if (shape.form == TypeForm::Nullable) return fail(node.source, "type.nullable-pointer", "Unwrap the pointer before dereferencing it.");
                    if (shape.form == TypeForm::Pointer) return shape.parts.front();
                    return pointer == deferred || shape.form == TypeForm::Nominal ? deferred : fail(node.source, "type.dereference", "Dereferencing requires a pointer.");
                }
                if (op == "~") {
                    const bool marker = context == ExpressionUse::Consuming;
                    const auto value = expression(file, prefix->operand);
                    if (value == error) return error;
                    if (category(file, prefix->operand, marker) == ValueCategory::Prvalue)
                        return fail(node.source, "type.void-place", marker ? "The void marker requires a named place." : "Voiding requires a place.");
                    return marker ? value : result.table.primitive("void");
                }
                if (op == "!") {
                    const auto type = expression(file, prefix->operand);
                    if (integerType(type)) {
                        const auto bits = record(file, prefix->operand).constantBits;
                        if (bits) record(file, id).constantBits = ~*bits & IntegerValue{TypeTable::width(result.table[type].name), false}.mask();
                    }
                    const auto& name = result.table[type].name;
                    if (name == "bool") {
                        if (const auto bits = record(file, prefix->operand).constantBits) record(file, id).constantBits = !*bits;
                        return type;
                    }
                    if (type == error) return error;
                    if (TypeTable::width(name) && !name.starts_with('f')) return type;
                    if (hasOperator(type, "!")) return deferred;
                    return condition(file, prefix->operand, type);
                }
                if (op == "+" || op == "-") {
                    auto value = expression(file, prefix->operand);
                    const auto& shape = result.table[value];
                    if (value == error) return error;
                    if (!TypeTable::width(shape.name)) {
                        if (value == deferred || shape.form == TypeForm::Parameter || mayHaveTraitMembers(value) || hasOperator(value, op)) return deferred;
                        if (shape.name == "^") return value;
                        return fail(node.source, "type.unary-operator", "This unary operator requires a numeric operand.");
                    }
                    if (op == "-" && shape.name.front() == 'u')
                        return fail(node.source, "type.unsigned-negation", "Unary minus requires a signed integer or floating-point operand.");
                    if (auto bits = record(file, prefix->operand).constantBits; bits && integerType(value)) {
                        IntegerValue integer{TypeTable::width(shape.name), shape.name.starts_with('i')};
                        if (op == "-" && *bits == integer.sign() && !wrapping)
                            return fail(node.source, "type.integer-operation", "This constant negation exceeds its integer range.");
                        record(file, id).constantBits = op == "-" ? (std::uint64_t{0} - *bits) & integer.mask() : *bits;
                    }
                    return value;
                }
                return deferred;
            }
            if (const auto* cast = std::get_if<ConversionExpr>(&syntax)) return conversion(file, id, *cast, expected);
            if (const auto* construct = std::get_if<ConstructionExpr>(&syntax)) {
                auto target = typeArgument(file, construct->constructor);
                return expression(file, construct->initializer, target);
            }
            if (const auto* init = std::get_if<InitializerExpr>(&syntax)) return initializer(file, node.source, *init, expected);
            if (const auto* assign = std::get_if<AssignmentExpr>(&syntax)) {
                const auto op = interner.text(assign->operation);
                const auto left = expression(file, assign->left);
                if (left == error) return error;
                if (left != deferred && category(file, assign->left) != ValueCategory::Place)
                    return fail(node.source, "type.assignment-place", "The left operand of an assignment must be a place.");
                if (left == deferred) return deferred;
                if (op == "=" || op == ":=") {
                    if (expression(file, assign->right, left) == error) return error;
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
                const auto source = expression(file, match->scrutinee, deferred, false, ExpressionUse::Consuming);
                return matchType(file, id, match->body, source, expected, context == ExpressionUse::Discarded, match->label);
            }
            if (const auto* unwrap = std::get_if<UnwrapExpr>(&syntax)) return unwrapType(file, id, *unwrap);
            if (const auto* branch = std::get_if<IfExpr>(&syntax)) {
                conditionHead(file, branch->head);
                controls.push_back({ControlKind::Value, branch->label, {id}, expected});
                auto a = branchType(file, branch->thenBranch, expected, false, context);
                auto b = branchType(file, branch->otherwise, expected, false, context);
                const auto common = commonResult(node.source, a, b, expected);
                finishBranches(file, common);
                return common;
            }
            return deferred;
        }

        inline ID commonResult(SourceRange at, ID a, ID b, ID expected) {
            if (a == error || b == error) return error;
            if (a == b || result.table[b].name == "^") return a;
            if (result.table[a].name == "^") return b;
            if (expected != deferred && expected != inferred) return expected;
            if (a == deferred || b == deferred) return deferred;
            if (result.table.accepts(a, b, false)) return a;
            if (result.table.accepts(b, a, false)) return b;
            return fail(at, "type.branch-value", "The branches must produce values of a common type.");
        }

        inline void finishBranches(FileID file, ID common) {
            if (common != deferred && common != inferred && common != error && result.table[common].name != "^") {
                for (auto expr : controls.back().values) {
                    auto& checked = record(file, expr);
                    if (checked.type != error && checked.expected == deferred && checked.type != common)
                        finish(file, expr, checked.type, common, false);
                }
            }
            controls.pop_back();
        }

        inline ID branchType(FileID file, BodySyntax body, ID expected, bool discarded, ExpressionUse context = ExpressionUse::Value) {
            if (const auto* expr = std::get_if<ExprID>(&body)) {
                if (!discarded) controls.back().values.push_back(*expr);
                return expression(file, *expr, discarded || expected == inferred ? deferred : expected, false,
                    context == ExpressionUse::Index ? context : discarded ? ExpressionUse::Discarded : ExpressionUse::Value);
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

        inline const Variant& variantItem(DeclarationRef ref) const {
            return std::get<Variant>(std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax).body.variants[ref.declarator]);
        }

        inline ID matchType(FileID file, ExprID id, const MatchBody& body, ID source, ID expected, bool discarded,
            std::optional<SpelledName> label, const std::vector<DeclarationRef>* failures = nullptr) {
            if (source == error || source == deferred || result.table[source].name == "^") return source;
            const auto* members = membersOf(source);
            if (members && !members->complete) return deferred;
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
                        if (found == members->names.end() || found->second.kind != "variant" ||
                            (identity(entry) && *identity(entry) != *identityOf(found->second))) {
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
                                    info.payload = specializeType(source, type(ref.file, *v.payload));
                                    if (bound != deferred && bound != info.payload) fail(p.source, "type.pattern-binding", "The alternatives bind different payload types.");
                                    bound = info.payload;
                                    bind(binding->name, bound);
                                }
                            }
                        }
                        exhaustive |= remaining.empty();
                    }
                    else {
                        const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[expr.index].syntax);
                        const auto number = [&](ExprID value) -> std::optional<std::uint64_t> {
                            auto actual = expression(file, value, source);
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
                if (!discarded) answer = commonResult(arm.at.source, answer, value, expected);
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
            const auto payload = successType(at, source, failures);
            if (payload == error || payload == deferred) return payload;
            const auto& handler = unwrap.handler;
            if (handler.match) {
                if (result.table[source].form == TypeForm::Nullable)
                    return fail(handler.match->arms.empty() ? handler.at.source : handler.match->arms.front().at.source, "type.unwrap-match", "A nullable value has no failure variants to match.");
                if (matchType(file, id, *handler.match, source, payload, result.table[payload].name == "void", {}, &failures) == error) return error;
            }
            else if (handler.action) {
                const auto op = interner.text(*handler.action);
                if (op == "return" && handler.value) expression(file, *handler.value, returnType);
                else if (op == "return" && returnType != deferred && result.table[returnType].name != "void") {
                    if (failures.empty()) {
                        if (result.table[returnType].form != TypeForm::Nullable) return fail(handler.at.source, "type.unwrap-return", "The function cannot forward a null value.");
                    }
                    else {
                        std::vector<DeclarationRef> targets;
                        if (successType(handler.at.source, returnType, targets) == error) return error;
                        for (auto failure : failures) {
                            const auto& v = variantItem(failure);
                            const bool found = std::ranges::any_of(targets, [&](auto ref) {
                                const auto& target = variantItem(ref);
                                return v.name && target.name && v.name->symbol == target.name->symbol && v.payload.has_value() == target.payload.has_value()
                                    && (!v.payload || result.table.accepts(type(ref.file, *target.payload), type(failure.file, *v.payload), false));
                            });
                            if (!found) return fail(handler.at.source, "type.unwrap-return", "The return type has no compatible failure variant.");
                        }
                    }
                }
                else if (op == "break" || op == "continue") record(file, id).exit = checkExit(file, handler.at.source, handler.label, handler.value, op == "continue");
            }
            else if (handler.value && expression(file, *handler.value, payload) == error) return error;
            return payload;
        }

        inline ExprID ungroup(FileID file, ExprID id) const {
            while (const auto* group = std::get_if<GroupExpr>(&ast(file).exprs[id.index].syntax)) id = group->expression;
            return id;
        }

        inline ValueCategory category(FileID file, ExprID id, bool namedOnly = false) {
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* group = std::get_if<GroupExpr>(&syntax)) return category(file, group->expression, namedOnly);
            if (const auto* post = std::get_if<PostfixExpr>(&syntax); post && interner.text(post->operation) == "!") return category(file, post->operand, namedOnly);
            return place(file, id, namedOnly) ? ValueCategory::Place : ValueCategory::Prvalue;
        }

        inline bool place(FileID file, ExprID id, bool marker) {
            id = ungroup(file, id);
            const auto& syntax = ast(file).exprs[id.index].syntax;
            if (const auto* member = std::get_if<MemberExpr>(&syntax))
                return !record(file, id).receiver.empty() ? false : member->dereference ? !marker : category(file, member->operand, marker) == ValueCategory::Place;
            if (const auto* prefix = std::get_if<PrefixExpr>(&syntax)) return !marker && interner.text(prefix->operation) == "*";
            if (const auto* subscript = std::get_if<IndexExpr>(&syntax)) {
                if (subscript->slice) return false;
                const auto container = result.table[record(file, subscript->operand).type].form;
                if (container != TypeForm::Array && container != TypeForm::Slice && container != TypeForm::Pointer) return true;
                const auto indexForm = result.table[record(file, subscript->index).type].form;
                if (indexForm == TypeForm::Range || indexForm == TypeForm::InclusiveRange) return false;
                return container == TypeForm::Array ? category(file, subscript->operand, marker) == ValueCategory::Place : !marker;
            }
            if (const auto* literal = std::get_if<LiteralExpr>(&syntax)) return interner.text(literal->spelling) == "self";
            if (!std::holds_alternative<NameExpr>(syntax) && !std::holds_alternative<PathExpr>(syntax)) return false;
            const auto* entry = use(file, id);
            return !entry || entry->target.kind == "receiver" || (entry->target.status != NameStatus::Builtin && entry->target.kind != "variant"
                && entry->target.kind != "FunctionDecl" && entry->target.kind != "method");
        }

        inline ExpressionUse parameterUse(const FunctionDecl* fn, std::size_t slot, const SemanticType& signature) const {
            if (signature.transfers[slot]) return ExpressionUse::Consuming;
            if (fn && fn->contracts && fn->parameters.items[slot].name) {
                const auto name = fn->parameters.items[slot].name->symbol;
                for (const auto& item : fn->contracts->items)
                    if (!item.path.empty() && item.path.front().symbol == name) return ExpressionUse::Consuming;
            }
            return ExpressionUse::Value;
        }

        inline const ComptimeArgumentList* typeArguments(FileID file, ExprID id) const {
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* name = std::get_if<NameExpr>(&node); name && name->arguments) return &*name->arguments;
            if (const auto* path = std::get_if<PathExpr>(&node); path && path->segment.arguments) return &*path->segment.arguments;
            return nullptr;
        }

        // Runtime and compile-time argument lists share the positional and named slot rules.
        template<typename Arg, typename Params>
        inline std::optional<std::size_t> argumentSlot(const Arg& arg, std::size_t position, bool named,
            const Params* params, std::vector<bool>& supplied) {
            auto slot = position;
            if (named != arg.name.has_value()) {
                fail(arg.at.source, "type.argument-style", "Use either named or positional arguments throughout this list.");
                return {};
            }
            if (arg.name) {
                if (!params) {
                    fail(arg.name->at.source, "type.argument-name", "This callable has no parameter names.");
                    return {};
                }
                const auto it = std::ranges::find_if(params->items, [&](const auto& p) { return p.name && p.name->symbol == arg.name->symbol; });
                if (it == params->items.end()) {
                    fail(arg.name->at.source, "type.argument-name", "No parameter has this name.");
                    return {};
                }
                slot = static_cast<std::size_t>(it - params->items.begin());
            }
            if (slot >= supplied.size()) {
                fail(arg.at.source, "type.argument-count", "The call has too many arguments.");
                return {};
            }
            if (supplied[slot]) {
                fail(arg.at.source, "type.duplicate-argument", "This parameter already has an argument.");
                return {};
            }
            supplied[slot] = true;
            return slot;
        }

        inline bool distribute(const Arguments& args, const Parameters* params, std::size_t count, std::vector<std::size_t>& slots, bool receiver = false) {
            std::vector<bool> supplied(count);
            if (receiver) supplied.front() = true;
            const bool named = !args.items.empty() && args.items.front().name.has_value();
            for (std::size_t i = 0; i < args.items.size(); ++i) {
                const auto& arg = args.items[i];
                const auto slot = argumentSlot(arg, i + static_cast<std::size_t>(receiver), named, params, supplied);
                if (!slot) return false;
                slots.push_back(*slot);
                if (arg.useDefault && (!params || params->items[*slot].defaults.empty())) {
                    fail(arg.at.source, "type.argument-default", "This parameter has no default value.");
                    return false;
                }
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (!supplied[i] && !(params && !params->items[i].defaults.empty())) {
                    fail(args.at.source, "type.argument-count", "The call is missing an argument.");
                    return false;
                }
            }
            return true;
        }

        enum struct ArgumentKind { Typed, Contextual, Quoted, GenericCall };
        enum struct DeductionMode { Final, Independent, WithDefaults };

        inline ArgumentKind argumentKind(FileID file, ExprID id) {
            id = ungroup(file, id);
            const auto& node = ast(file).exprs[id.index].syntax;
            if (const auto* lit = std::get_if<LiteralExpr>(&node)) {
                if (lit->tokenKind == TokenKind::Character || lit->tokenKind == TokenKind::String) return ArgumentKind::Quoted;
                if (interner.text(lit->spelling) == "void") return ArgumentKind::Contextual;
            }
            if (literals(file).matches(id) || std::holds_alternative<InitializerExpr>(node)) return ArgumentKind::Contextual;
            auto name = id;
            if (const auto* call = std::get_if<CallExpr>(&node)) {
                name = ungroup(file, call->callee);
                if (const auto* ref = identity(use(file, name)); ref && generics.contains({ref->file, ref->declaration.index}))
                    return ArgumentKind::GenericCall;
            }
            if (std::holds_alternative<NameExpr>(ast(file).exprs[name.index].syntax)) {
                const auto* entry = use(file, name);
                if (entry && entry->target.status == NameStatus::None) return ArgumentKind::Contextual;
            }
            return ArgumentKind::Typed;
        }

        inline ID attachInstance(FileID file, ExprID id, ExprID callee, DeclarationRef ref, const std::vector<ID>& args, ID signature) {
            const auto key = std::make_pair(Site{ref.file, ref.declaration.index}, args);
            auto found = instanceIDs.find(key);
            if (found == instanceIDs.end()) {
                const auto site = ast(file).exprs[id.index].source;
                std::optional<std::size_t> parent;
                if (current && current->contains(site)) parent = currentID;
                std::size_t recursiveDepth = 0;
                for (auto ancestor = parent; ancestor; ancestor = result.instances[*ancestor].parent) {
                    const auto& caller = result.instances[*ancestor];
                    if (caller.source.file == ref.file && caller.declaration == ref.declaration && ++recursiveDepth == 64)
                        return fail(site, "type.instantiation-depth", "This recursive call keeps creating distinct function instantiations.");
                }
                found = instanceIDs.emplace(key, result.instances.size()).first;
                result.instances.push_back({ast(ref.file).decls[ref.declaration.index].source, ref.declaration, args, signature, parent});
            }
            record(file, callee) = {signature, {}, {}, found->second};
            record(file, callee).target = ref;
            record(file, callee).category = ValueCategory::Prvalue;
            record(file, id).target = ref;
            record(file, id).instance = found->second;
            return result.table[signature].parts.front();
        }

        inline ID nestedCallType(FileID file, ExprID id, DeductionMode mode) {
            id = ungroup(file, id);
            const auto& call = std::get<CallExpr>(ast(file).exprs[id.index].syntax);
            const auto actual = callType(file, id, call, deferred, mode);
            if (actual != deferred) record(file, id).type = actual;
            return actual;
        }

        inline ID genericCall(FileID file, ExprID id, const CallExpr& call, ID expected, DeclarationRef ref,
            const FunctionDecl& fn, const GenericFunction& generic, DeductionMode mode) {
            if (generic.signature == deferred || generic.signature == error) return generic.signature;
            const auto callee = ungroup(file, call.callee);
            const auto& params = *fn.comptimeParameters;
            std::vector<ID> types(params.items.size(), deferred);
            std::vector<bool> fixed(types.size());
            if (const auto* list = typeArguments(file, callee)) {
                bool named = false;
                for (std::size_t i = 0; i < list->items.size(); ++i) {
                    const auto* arg = std::get_if<ComptimeArgument>(&list->items[i]);
                    if (!arg || arg->expansion) return deferred;
                    if (!i) named = arg->name.has_value();
                    const auto slot = argumentSlot(*arg, i, named, &params, fixed);
                    if (!slot) return error;
                    if (arg->useDefault) {
                        if (params.items[*slot].defaults.empty())
                            return fail(arg->at.source, "type.argument-default", "This type parameter has no default.");
                    }
                    else if (arg->value) {
                        types[*slot] = typeArgument(file, *arg->value);
                        if (types[*slot] == error || types[*slot] == deferred) return types[*slot];
                    }
                }
            }

            std::vector<std::size_t> slots;
            if (!distribute(call.arguments, &fn.parameters, fn.parameters.items.size(), slots)) return error;
            record(file, id).argumentSlots = slots;
            const auto& patterns = result.table[generic.signature].parts;
            struct Input {
                ExprID id;
                ID pattern;
                ArgumentKind kind;
                ExpressionUse use;
                std::optional<ID> actual{};
            };
            std::vector<Input> inputs;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                if (const auto value = call.arguments.items[i].value)
                    inputs.push_back({*value, result.table.valueType(patterns[slots[i] + 1]), argumentKind(file, *value),
                        parameterUse(&fn, slots[i], result.table[generic.signature])});
            }
            const auto deduce = [&](Input& input, ID actual, const std::vector<bool>& locked) {
                if (actual == error) return false;
                const auto match = generic.match(result.table, input.pattern, actual, types, locked);
                if (match == GenericFunction::Match::Success) return true;
                const auto at = ast(file).exprs[input.id.index].source;
                if (match == GenericFunction::Match::Conflict)
                    fail(at, "type.deduction-conflict", "The arguments deduce different types for the same type parameter.");
                else
                    fail(at, "type.mismatch", "Expected " + result.table.spelling(input.pattern) + ", got " + result.table.spelling(actual) + ".");
                return false;
            };
            const auto explicitTypes = types;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Typed) continue;
                const auto context = generic.substitute(result.table, input.pattern, explicitTypes);
                input.actual = expression(file, input.id, context, true, input.use);
                if (!deduce(input, *input.actual, fixed)) return error;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall) continue;
                const auto actual = nestedCallType(file, input.id, DeductionMode::Independent);
                if (actual == deferred) continue;
                input.actual = actual;
                if (!deduce(input, actual, fixed)) return error;
            }
            if (mode == DeductionMode::Independent && std::ranges::find(types, deferred) != types.end()) return deferred;
            auto locked = fixed;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            if (expected != inferred && expected != deferred) {
                const auto match = generic.match(result.table, result.table.valueType(patterns.front()), expected, types, locked, true);
                if (match == GenericFunction::Match::Conflict)
                    return fail(ast(file).exprs[id.index].source, "type.deduction-conflict", "The expected return type gives conflicting type arguments.");
            }
            // Explicit auto selects a default even when the call has another source of type information.
            for (std::size_t i = 0; i < types.size(); ++i)
                if (fixed[i] && types[i] == deferred) types[i] = generic.substitute(result.table, generic.defaults[i], types);
            const auto contextualTypes = types;
            for (std::size_t i = 0; i < types.size(); ++i) locked[i] = fixed[i] || types[i] != deferred;
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::Quoted || generic.substitute(result.table, input.pattern, contextualTypes) != deferred) continue;
                const auto actual = expression(file, input.id);
                if (!deduce(input, actual, locked)) return error;
                input.actual = actual;
            }
            for (auto& input : inputs) {
                if (input.kind != ArgumentKind::GenericCall || input.actual || generic.substitute(result.table, input.pattern, types) != deferred) continue;
                // With no outer context, an inner call may still have a natural string type or a default of its own.
                const auto actual = nestedCallType(file, input.id, DeductionMode::WithDefaults);
                if (actual == deferred) continue;
                input.actual = actual;
                if (!deduce(input, actual, locked)) return error;
            }
            for (std::size_t i = 0; i < types.size(); ++i) {
                if (types[i] == deferred) types[i] = generic.substitute(result.table, generic.defaults[i], types);
                if (types[i] == error) return error;
                if (types[i] == deferred && mode != DeductionMode::Final) return deferred;
                if (types[i] == deferred)
                    return fail(ast(file).exprs[id.index].source, "type.deduction-missing",
                        "Supply a type argument for '" + std::string(interner.text(params.items[i].name->symbol)) + "'.");
            }
            const auto signature = generic.substitute(result.table, generic.signature, types);
            bool valid = true;
            for (const auto& input : inputs) {
                const auto want = generic.substitute(result.table, input.pattern, types);
                const auto actual = input.actual ? finish(file, input.id, *input.actual, want, true) : expression(file, input.id, want, true, input.use);
                if (actual == error) valid = false;
            }
            return valid ? attachInstance(file, id, call.callee, ref, types, signature) : error;
        }

        inline ID callType(FileID file, ExprID id, const CallExpr& call, ID expected, DeductionMode mode = DeductionMode::Final) {
            const auto calleeID = ungroup(file, call.callee);
            const auto* entry = use(file, calleeID);
            if (const auto* path = std::get_if<PathExpr>(&ast(file).exprs[calleeID.index].syntax); path && path->segment.name
                && interner.text(path->segment.name->symbol) == "wrapping") {
                const auto* base = std::get_if<ExprID>(&path->base);
                const auto* name = base ? std::get_if<NameExpr>(&ast(file).exprs[base->index].syntax) : nullptr;
                if (name && name->compiler && name->name && interner.text(name->name->symbol) == "#arith") {
                    if (call.arguments.items.size() != 1 || !call.arguments.items.front().value)
                        return fail(call.arguments.at.source, "type.argument-count", "Wrapping takes one expression.");
                    const auto saved = std::exchange(wrapping, true);
                    const auto expr = *call.arguments.items.front().value;
                    auto value = expression(file, expr, expected);
                    wrapping = saved;
                    record(file, id).constantBits = record(file, expr).constantBits;
                    record(file, id).builtin = "wrapping";
                    return value;
                }
            }
            if (const auto constructed = variant(file, calleeID, expected, &call.arguments)) {
                record(file, call.callee).category = ValueCategory::Prvalue;
                record(file, call.callee).type = *constructed;
                record(file, call.callee).expected = expected;
                record(file, id).target = record(file, calleeID).target;
                return *constructed;
            }
            if (std::ranges::any_of(call.arguments.items, [](const Argument& a) { return a.expansion; })) return deferred;
            const FunctionDecl* function = nullptr;
            if (const auto* ref = identity(entry)) {
                const auto& decl = ast(ref->file).decls[ref->declaration.index].syntax;
                if (const auto* fn = std::get_if<FunctionDecl>(&decl)) {
                    const auto generic = generics.find({ref->file, ref->declaration.index});
                    if (generic != generics.end()) return genericCall(file, id, call, expected, *ref, *fn, generic->second, mode);
                    if (auto it = owners.find({ref->file, ref->declaration.index}); it != owners.end() && typeParameters.contains(it->second)) {
                        // Static member deduction with type parameters belongs to the comptime phase.
                        return deferred;
                    }
                    if (!fn->comptimeParameters && typeArguments(file, calleeID))
                        return fail(ast(file).exprs[calleeID.index].source, "type.argument-count", "This function has no compile-time parameters.");
                    function = fn;
                }
            }
            const auto callee = expression(file, call.callee, deferred, false, ExpressionUse::Callee);
            if (callee == deferred && function && function->comptimeParameters) {
                // Record places even when the pack's parameter types are still unknown.
                for (const auto& arg : call.arguments.items) if (arg.value) {
                    const auto& syntax = ast(file).exprs[arg.value->index].syntax;
                    if (std::holds_alternative<CallExpr>(syntax) || std::holds_alternative<MemberExpr>(syntax)
                        || std::holds_alternative<IndexExpr>(syntax) || std::holds_alternative<NameExpr>(syntax)) expression(file, *arg.value);
                }
                const auto returns = type(identity(entry)->file, function->result);
                if (result.table[returns].name == "void") return returns;
            }
            if (callee == deferred || callee == error) {
                for (const auto& arg : call.arguments.items)
                    if (arg.value && std::holds_alternative<CallExpr>(ast(file).exprs[arg.value->index].syntax)) expression(file, *arg.value);
                return callee;
            }
            const auto& shape = result.table[callee];
            if (shape.form == TypeForm::Iterator) {
                if (!call.arguments.items.empty()) return fail(call.arguments.at.source, "type.argument-count", "An iterator is resumed without arguments.");
                return result.table[shape.parts.back()].name == "^" ? shape.parts.front() : deferred;
            }
            if (shape.name == "^") return callee;
            if (shape.form != TypeForm::Function && shape.form != TypeForm::Closure)
                return fail(ast(file).exprs[call.callee.index].source, "type.not-callable", "A value of type " + result.table.spelling(callee) + " cannot be called.");
            std::vector<std::size_t> slots;
            const auto& selected = record(file, calleeID);
            record(file, id).target = selected.target;
            record(file, id).receiver = selected.receiver;
            record(file, id).builtin = selected.builtin;
            if (selected.target) function = std::get_if<FunctionDecl>(&ast(selected.target->file).decls[selected.target->declaration.index].syntax);
            const bool bound = function && !selected.receiver.empty();
            if (function && !bound && !function->parameters.items.empty() && function->parameters.items.front().receiver) {
                const auto& self = function->parameters.items.front();
                record(file, id).receiver = self.transfer ? "~self" : self.mutableReceiver ? "self!" : "self";
            }
            if (!distribute(call.arguments, function ? &function->parameters : nullptr, shape.parts.size() - 1, slots, bound)) return error;
            record(file, id).argumentSlots = slots;
            bool argumentsOK = true;
            for (std::size_t i = 0; i < slots.size(); ++i)
                if (const auto value = call.arguments.items[i].value)
                    if (expression(file, *value, shape.parts[slots[i] + 1], true, parameterUse(function, slots[i], shape)) == error) argumentsOK = false;
            return argumentsOK ? shape.parts.front() : error;
        }

        inline ID destructuredField(const NameIndex::TypeMembers& members, const SpelledName& field) {
            const auto found = members.names.find(field.symbol);
            if (found == members.names.end() && !members.complete) return deferred;
            const auto spelling = std::string(interner.text(field.symbol));
            if (found == members.names.end() || found->second.kind != "field")
                return fail(field.at.source, "type.destructuring-field", "The source type has no field named '" + spelling + "'.");
            if (!members.fieldVisible(field.symbol, field.at.source, interner))
                return fail(field.at.source, "type.private-field", "Field '" + spelling + "' is private here.");
            return declarationType(std::get<DeclarationRef>(*found->second.identity));
        }

        inline void positionalDestructuring(FileID file, const DestructuringStmt& stmt) {
            const auto owner = expression(file, stmt.initializer);
            if (owner == deferred || owner == error) return;
            const auto& shape = result.table[owner];
            const auto* members = membersOf(owner);
            if (members && !members->complete) return;
            const auto at = ast(file).exprs[stmt.initializer.index].source;
            if ((!members || members->enumeration) && shape.form != TypeForm::Array) {
                fail(at, "type.destructuring-source", "Positional destructuring needs a positional type or a fixed array.");
                return;
            }
            if (members) for (const auto ref : members->fields) {
                const auto& field = fieldBinding(ref);
                if (field.name && !members->fieldVisible(field.name->symbol, at, interner)) {
                    fail(at, "type.private-field", "All fields must be visible for positional destructuring.");
                    return;
                }
            }
            const auto length = members ? members->fields.size() : shape.length.value_or(0);
            if (stmt.bindings.size() != length) { fail(at, "type.destructuring-count", "The number of bindings must equal the number of elements."); return; }
            for (std::size_t i = 0; i < length; ++i) {
                const auto [name, field] = stmt.names(stmt.bindings[i]);
                if (!name) continue;
                const auto element = members ? destructuredField(*members, {name->at, fieldBinding(members->fields[i]).name->symbol}) : shape.parts.front();
                bind(*name, stmt.mutableBindings ? result.table.wrap(TypeForm::Mutable, element) : result.table.valueType(element));
            }
        }

        inline void namedDestructuring(FileID file, const DestructuringStmt& stmt) {
            const auto owner = expression(file, stmt.initializer);
            const auto& shape = result.table[owner];
            const NameIndex::TypeMembers* members = nullptr;
            auto unknown = owner == error ? error : deferred;
            if (shape.form == TypeForm::Nominal && shape.declaration) {
                const auto& [source, id] = *shape.declaration;
                if (std::holds_alternative<TypeDecl>(ast(source).decls[id].syntax)) {
                    const auto found = index.members.find(*shape.declaration);
                    if (found == index.members.end()) return;
                    members = &found->second;
                }
            }
            if (!members && owner != deferred && owner != error)
                unknown = fail(ast(file).exprs[stmt.initializer.index].source, "type.destructuring-source", "Named destructuring requires a compound value.");
            for (const auto& slot : stmt.bindings) {
                const auto [name, field] = stmt.names(slot);
                if (!name) continue;
                auto value = members && field ? result.table.valueType(destructuredField(*members, *field)) : unknown;
                bind(*name, stmt.mutableBindings ? result.table.wrap(TypeForm::Mutable, value) : value);
            }
        }

        inline std::optional<ControlTarget> checkExit(FileID file, SourceRange at, const std::optional<SpelledName>& label, std::optional<ExprID> value, bool continuing) {
            for (std::size_t n = controls.size(); n > 0; --n) {
                const auto frame = controls[n - 1];
                if (label) {
                    if (!frame.label || frame.label->symbol != label->symbol) continue;
                }
                else if (frame.kind != (value ? ControlKind::Value : ControlKind::Loop)) continue;
                if ((value && frame.kind != ControlKind::Value) || (continuing && frame.kind != ControlKind::Loop) || (!value && frame.kind == ControlKind::Value)) {
                    fail(at, "type.break-target", "This exit cannot supply the value required by its target.");
                    return {};
                }
                if (value) {
                    const auto actual = expression(file, *value, frame.expected == inferred ? deferred : frame.expected);
                    controls[n - 1].value = frame.value == deferred ? actual : commonResult(at, frame.value, actual, frame.expected);
                    controls[n - 1].values.push_back(*value);
                }
                if (!continuing && reachable) controls[n - 1].exits = true;
                return frame.target;
            }
            if (!label) fail(at, "type.break-target", "There is no enclosing target for this exit.");
            return {};
        }

        inline ID successType(SourceRange at, ID source, std::vector<DeclarationRef>& failures) {
            if (source == deferred || source == error) return source;
            if (result.table[source].form == TypeForm::Nullable) return result.table[source].parts.front();
            if (const auto* members = membersOf(source); members && members->enumeration) {
                if (!members->complete && result.table[source].parts.empty()) return deferred;
                std::optional<ID> success;
                for (auto ref : members->blocks) {
                    const auto& decl = std::get<EnumDecl>(ast(ref.file).decls[ref.declaration.index].syntax);
                    bool failing = false;
                    for (std::size_t i = 0; i < decl.body.variants.size(); ++i) {
                        const auto* variant = std::get_if<Variant>(&decl.body.variants[i]);
                        if (!variant) { failing = true; continue; }
                        if (failing) failures.push_back({ref.file, ref.declaration, i});
                        else success = variant->payload ? specializeType(source, type(ref.file, *variant->payload)) : result.table.primitive("void");
                    }
                }
                if (!failures.empty() && success) return *success;
            }
            return fail(at, "type.unwrap", "Unwrapping requires a nullable value or an enum with failure variants.");
        }

        inline void conditionHead(FileID file, const ConditionHead& head) {
            const auto source = expression(file, head.condition);
            if (!head.type) { condition(file, head.condition, source); return; }
            std::vector<DeclarationRef> failures;
            const auto success = successType(head.at.source, source, failures);
            const auto want = result.table.valueType(type(file, *head.type));
            if (result.table[success].name == "void" && want == inferred) {
                fail(head.at.source, "type.unwrap-binding", "This success variant has no payload to bind.");
            }
            else if (!result.table.accepts(want, success, false)) fail(head.at.source, "type.unwrap-binding", "The success value does not match the declared binding type.");
            auto binding = want == inferred ? success : want;
            if (result.table[type(file, *head.type)].form == TypeForm::Mutable) binding = result.table.wrap(TypeForm::Mutable, binding);
            bind(head.name, binding);
        }

        inline TypedStatement& statementRecord(FileID file, StmtID id) {
            const auto at = ast(file).stmts[id.index].source;
            return current && current->contains(at) ? current->statements[id.index] : result.files.at(file).statements[id.index];
        }

        inline bool statement(FileID file, StmtID id, ID returns) {
            const bool normal = checkStatement(file, id, returns);
            statementRecord(file, id).type = result.table.primitive(normal ? "void" : "^");
            return normal;
        }

        inline bool checkStatement(FileID file, StmtID id, ID returns) {
            const auto& node = ast(file).stmts[id.index];
            const auto& syntax = node.syntax;
            if (const auto* block = std::get_if<BlockStmt>(&syntax)) {
                const bool entry = reachable;
                bool normal = !block->hole;
                for (auto item : block->statements) {
                    reachable = entry && normal;
                    if (!statement(file, item, returns)) normal = false;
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
                if (unpack->positional) positionalDestructuring(file, *unpack);
                else namedDestructuring(file, *unpack);
            }
            else if (const auto* jump = std::get_if<BreakStmt>(&syntax)) {
                statementRecord(file, id).target = checkExit(file, node.source, jump->label, jump->value, false);
                return false;
            }
            else if (const auto* next = std::get_if<ContinueStmt>(&syntax)) {
                statementRecord(file, id).target = checkExit(file, node.source, next->label, {}, true);
                return false;
            }
            else if (const auto* ret = std::get_if<ReturnStmt>(&syntax)) {
                if (result.table[returns].name == "^") {
                    if (!ret->value || result.table[expression(file, *ret->value)].name != "^")
                        fail(node.source, "type.noreturn", "A function returning ^ cannot return.");
                }
                else if (ret->value) expression(file, *ret->value, returns);
                else if (returns != deferred && returns != error && result.table[returns].name != "void")
                    fail(node.source, "type.return-value", "A return value of type " + result.table.spelling(returns) + " is required.");
                return false;
            }
            else if (const auto* body = std::get_if<ExpressionBodyStmt>(&syntax)) {
                expression(file, body->expression, returns);
                return false;
            }
            else if (const auto* stmt = std::get_if<ExpressionStmt>(&syntax))
                return result.table[expression(file, stmt->expression, deferred, false, ExpressionUse::Discarded)].name != "^";
            else if (const auto* branch = std::get_if<IfStmt>(&syntax)) {
                conditionHead(file, branch->head);
                controls.push_back({ControlKind::Statement, branch->label, {id}});
                const auto& head = record(file, branch->head.condition);
                const auto known = result.table[head.type].name == "bool" ? head.constantBits : std::nullopt;
                const bool entry = reachable;
                reachable = entry && (!known || *known);
                const bool yes = statement(file, branch->thenBranch, returns) && (!known || *known);
                reachable = entry && (!known || !*known);
                const bool no = (!branch->otherwise || statement(file, *branch->otherwise, returns)) && (!known || !*known);
                reachable = entry;
                const bool exits = controls.back().exits;
                controls.pop_back();
                return result.table[record(file, branch->head.condition).type].name != "^" && (yes || no || exits);
            }
            else if (const auto* loop = std::get_if<ForStmt>(&syntax)) {
                controls.push_back({ControlKind::Loop, loop->label, {id}});
                const bool entry = reachable;
                bool canFinish = loop->head.has_value();
                bool enters = true;
                if (loop->head) {
                    if (const auto* c = std::get_if<CStyleFor>(&*loop->head)) {
                        if (c->initializer) std::visit([&](auto init) {
                            if constexpr (std::is_same_v<decltype(init), DeclID>) {
                                declaration(file, init, true);
                                if (const auto* vars = std::get_if<VariableDecl>(&ast(file).decls[init.index].syntax))
                                    for (const auto& item : vars->declarators)
                                        if (result.table[record(file, item.initializer).type].name == "^") enters = false;
                            }
                            else enters = result.table[expression(file, init)].name != "^";
                        }, *c->initializer);
                        const auto value = expression(file, c->condition);
                        condition(file, c->condition, value);
                        enters &= result.table[value].name != "^";
                        const auto bits = result.table[value].name == "bool" ? record(file, c->condition).constantBits : std::nullopt;
                        canFinish = enters && (!bits || !*bits);
                        enters &= !bits || *bits;
                        reachable = entry && enters;
                        if (c->step) expression(file, *c->step);
                    }
                    else if (const auto* iterator = std::get_if<IteratorFor>(&*loop->head)) {
                        if (const auto* range = std::get_if<RangeExpr>(&ast(file).exprs[iterator->iterable.index].syntax)) {
                            const auto binding = iterator->type ? type(file, *iterator->type) : deferred;
                            const auto item = result.table.valueType(binding);
                            if (item == inferred && range->first && range->last && literals(file).matches(*range->first) && literals(file).matches(*range->last))
                                fail(node.source, "type.iteration-type", "Give the loop variable a type to determine the range bounds.");
                            const auto value = rangeType(file, *range, item == inferred ? deferred : item);
                            finish(file, iterator->iterable, value, deferred, false);
                            if (value != error && value != deferred) {
                                statementRecord(file, id).iterator = iteratorType(file, iterator->iterable, value, result.table[binding].form == TypeForm::Mutable);
                                const auto element = result.table[value].parts.front();
                                bind(iterator->name, result.table[binding].form == TypeForm::Mutable ? result.table.wrap(TypeForm::Mutable, element) : element);
                            }
                        }
                        else {
                            const auto source = expression(file, iterator->iterable);
                            const auto binding = iterator->type ? type(file, *iterator->type) : inferred;
                            const auto iter = iteratorType(file, iterator->iterable, source, result.table[binding].form == TypeForm::Mutable);
                            const auto& shape = result.table[iter];
                            if (shape.form == TypeForm::Iterator) {
                                statementRecord(file, id).iterator = iter;
                                const auto& pointer = result.table[shape.parts.front()];
                                if (pointer.form == TypeForm::Pointer) {
                                    const auto item = result.table.valueType(pointer.parts.front());
                                    const auto declared = result.table.valueType(binding);
                                    if (declared != inferred && declared != item) fail(node.source, "type.iteration-type", "The loop binding must match the element type.");
                                    const bool mutableBinding = result.table[binding].form == TypeForm::Mutable;
                                    if (mutableBinding && result.table[pointer.parts.front()].form != TypeForm::Mutable)
                                        fail(iterator->at.source, "own.loop-grant", "The iterable must grant access to mutable elements.");
                                    bind(iterator->name, mutableBinding ? result.table.wrap(TypeForm::Mutable, item) : item);
                                }
                                canFinish = result.table[shape.parts.back()].name != "^";
                            }
                            else if (shape.name == "^") enters = canFinish = false;
                        }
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

        inline void checkLayout(ID value, std::set<ID>& inspected, std::set<ID>& visiting) {
            const auto* members = membersOf(value);
            if (!members || !members->complete || inspected.contains(value)) return;
            visiting.insert(value);
            const auto inspect = [&](ID child, SourceRange at) {
                while (result.table[child].form == TypeForm::Array) {
                    if (result.table[child].length == 0) return;
                    child = result.table[child].parts.front();
                }
                child = result.table.valueType(child);
                if (visiting.contains(child)) fail(at, "type.recursive-layout", "This field or payload would make the value contain itself.");
                else checkLayout(child, inspected, visiting);
            };
            std::set<std::size_t> fieldNames;
            for (auto field : members->fields) {
                const auto& item = fieldBinding(field);
                if (item.name && !fieldNames.insert(item.name->symbol.index).second)
                    fail(item.name->at.source, "type.duplicate-field", "This field name is already declared.");
                inspect(declarationType(field), item.at.source);
            }
            if (members->enumeration) for (const auto& [name, target] : members->names) {
                if (target.kind != "variant") continue;
                const auto ref = *identityOf(target);
                const auto& variant = variantItem(ref);
                if (variant.payload) inspect(type(ref.file, *variant.payload), variant.at.source);
            }
            visiting.erase(value);
            inspected.insert(value);
        }

        inline void checkEnum(DeclarationRef declaration, const EnumDecl& decl, ID enumType) {
            const auto file = declaration.file;
            const auto* members = membersOf(enumType);
            if (!members || !members->complete || decl.body.variants.empty()) return;
            const auto tag = enumTag(*members);
            auto& layout = result.enums[enumType];
            layout.tag = tag;
            const bool untagged = result.table[tag].name == "void";
            if (!untagged && tag != inferred && !result.table[tag].name.starts_with('u')) {
                if (decl.tagType) fail(ast(file).types[decl.tagType->index].source, "type.enum-tag", "An enum tag must be unsigned or void.");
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
                if (!failing && ++successes == 2) second = item->at.source;
                if (item->payload) layout.payloadTypes[{file, item->payload->index}] = specializeType(enumType, type(file, *item->payload));
                if (untagged) {
                    if (!item->payload || item->tag || failing) fail(item->at.source, "type.untagged-variant", "An untagged variant requires a payload and cannot have a discriminant or be a failure.");
                    continue;
                }
                if (item->tag) {
                    overflow = false;
                    next.reset();
                    const auto t = expression(file, *item->tag, tag == inferred ? deferred : tag);
                    if (t == error || t == deferred) { next.reset(); continue; }
                    if (!result.table[t].name.starts_with('u')) { fail(item->at.source, "type.enum-tag", "A discriminant must be unsigned."); continue; }
                    next = record(file, *item->tag).constantBits;
                    if (!next) { fail(item->at.source, "type.enum-constant", "A discriminant must be compile-time known."); continue; }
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
        }

        inline void checkParameterDefault(FileID file, ExprID value, ID expected) {
            if (expression(file, value, expected) != error) checkDefaultStorage(file, value);
        }

        inline void checkDefaultStorage(FileID file, ExprID value) {
            const auto id = ungroup(file, value);
            const auto& node = ast(file).exprs[id.index];
            if (record(file, id).stringSliceLength) {
                fail(node.source, "type.default-address", "A string slice has a static address. A parameter default must be compile-time known.");
            }
            else if (const auto* construct = std::get_if<ConstructionExpr>(&node.syntax)) checkDefaultStorage(file, construct->initializer);
            else if (const auto* init = std::get_if<InitializerExpr>(&node.syntax)) {
                for (const auto& item : init->items)
                    if (item.value) checkDefaultStorage(file, *item.value);
            }
            else if (const auto* name = use(file, id); name && std::holds_alternative<NameExpr>(node.syntax)
                && (name->target.kind == "parameter" || name->target.kind == "receiver" || (name->target.binding && mutableStorage(file, id))))
                fail(node.source, "type.default-constant", "A runtime binding cannot be used in a default value.");
            else if (const auto* call = std::get_if<CallExpr>(&node.syntax)) {
                // Variant constructors store their payload as part of the default value.
                if (result.table[record(file, call->callee).type].form == TypeForm::Nominal)
                    for (const auto& arg : call->arguments.items) {
                        if (arg.value) checkDefaultStorage(file, *arg.value);
                    }
                else if (record(file, id).target) fail(node.source, "type.default-constant", "Calling a function is not compile-time known.");
            }
        }

        inline bool containsYield(FileID file, SourceRange body) const {
            const auto inside = [](SourceRange outer, SourceRange inner) {
                return outer.begin <= inner.begin && inner.end <= outer.end;
            };
            const auto& tree = ast(file);
            return std::ranges::any_of(tree.stmts, [&](const auto& stmt) {
                return std::holds_alternative<YieldStmt>(stmt.syntax) && inside(body, stmt.source)
                    && !std::ranges::any_of(tree.exprs, [&](const auto& expr) {
                        return std::holds_alternative<LambdaExpr>(expr.syntax) && inside(body, expr.source) && inside(expr.source, stmt.source);
                    });
            });
        }

        inline void functionBody(FileID file, const FunctionDecl& fn, ID callable) {
            auto parts = result.table[callable].parts;
            if (parts.empty()) {
                parts.push_back(type(file, fn.result));
                for (const auto& p : fn.parameters.items) parts.push_back(p.type ? type(file, *p.type) : deferred);
            }
            for (std::size_t i = 0; i < fn.parameters.items.size(); ++i) {
                const auto& param = fn.parameters.items[i];
                auto bindingType = parts[i + 1];
                if (param.transfer && (param.mutableReceiver || (param.type && result.table[type(file, *param.type)].form == TypeForm::Mutable)))
                    bindingType = result.table.wrap(TypeForm::Mutable, bindingType);
                bind(param.name, bindingType);
                for (auto value : param.defaults) checkParameterDefault(file, value, parts[i + 1]);
            }
            if (fn.body) {
                if (result.table[parts.front()].form == TypeForm::Iterator && containsYield(file, ast(file).stmts[fn.body->index].source)) return;
                const auto savedReturn = std::exchange(returnType, parts.front());
                auto savedControls = std::exchange(controls, {});
                const auto entry = std::exchange(reachable, true);
                const auto at = ast(file).stmts[fn.body->index].source;
                if (statement(file, *fn.body, parts.front()) && result.table[parts.front()].name != "void" && !index.files.at(file)->hasError(at))
                    fail(closing(at), "type.return-path", "The end of this function is reachable without a return value.");
                reachable = entry;
                controls = std::move(savedControls);
                returnType = savedReturn;
            }
        }

        inline void declaration(FileID file, DeclID id, bool body) {
            const auto& syntax = ast(file).decls[id.index].syntax;
            const DeclarationRef ref{file, id};
            if (const auto* exported = std::get_if<ExportDecl>(&syntax)) declaration(file, exported->declaration, body);
            else if (const auto* member = std::get_if<MemberDecl>(&syntax)) declaration(file, member->declaration, body);
            else if (const auto* alias = std::get_if<AliasDecl>(&syntax)) bind(alias->name, declarationType(ref));
            else if (const auto* record = std::get_if<TypeDecl>(&syntax)) {
                bind(record->name, declarationType(ref));
                if (!record->parameters && !record->condition)
                    for (auto child : record->body.members) declaration(file, child, body);
            }
            else if (const auto* enumeration = std::get_if<EnumDecl>(&syntax)) {
                bind(enumeration->name, declarationType(ref));
                if (body && !enumeration->parameters && !enumeration->condition && !enumeration->trait) checkEnum(ref, *enumeration, declarationType(ref));
                if (!enumeration->parameters && !enumeration->condition && !enumeration->trait)
                    for (auto child : enumeration->body.members) declaration(file, child, body);
            }
            else if (const auto* d = std::get_if<DestructorDecl>(&syntax); d && body) {
                auto owner = ownerType(file, id);
                bind(d->receiver, d->mutableReceiver ? result.table.wrap(TypeForm::Mutable, owner) : owner);
                const auto saved = std::exchange(returnType, result.table.primitive("void"));
                statement(file, d->body, returnType);
                returnType = saved;
            }
            else if (const auto* d = std::get_if<DupDecl>(&syntax); d && body && d->condition)
                expression(file, d->condition->expression, result.table.primitive("bool"));
            else if (const auto* cond = std::get_if<ConditionDecl>(&syntax); cond && body && cond->body) {
                const auto owner = ownerType(file, id);
                bind(cond->receiver, owner);
                const auto* members = membersOf(owner);
                if (members && members->conditions.front() != ref) fail(ast(file).decls[id.index].source, "type.condition-duplicate", "The type already declares a condition block.");
                if (hasOperator(owner, "!")) fail(ast(file).decls[id.index].source, "type.condition-operator", "A condition block and op! cannot coexist.");
                const auto want = result.table.primitive("bool");
                const auto saved = std::exchange(returnType, want);
                if (statement(file, *cond->body, want)) fail(closing(ast(file).stmts[cond->body->index].source), "type.return-path", "A condition block must return bool.");
                returnType = saved;
            }
            else if (const auto* fn = std::get_if<FunctionDecl>(&syntax)) {
                const auto callable = declarationType(ref);
                bind(fn->name, callable);
                if (body && fn->name && interner.text(fn->name->symbol) == "main" && !ast(file).module && !owners.contains({file, id.index})) {
                    if (fn->comptimeParameters) fail(fn->comptimeParameters->at.source, "type.entry-parameters", "The entry point cannot have compile-time parameters.");
                    const auto returns = type(file, fn->result);
                    const auto at = ast(file).types[fn->result.index].source;
                    if (returns != error && returns != deferred && returns != inferred && result.table[returns].name != "i32"
                        && !std::ranges::any_of(names.at(file).diagnostics, [&](const Diagnostic& d) { return d.code == "resolve.entry-result" && d.range.begin == at.begin; }))
                        fail(at, "type.entry-result", "The entry point must return i32.");
                }
                if (body && type(file, fn->result) == inferred) fail(ast(file).types[fn->result.index].source, "type.return-type", "Write the return type of a named function.");
                if (!body || fn->comptimeParameters || fn->condition || (callable == deferred && type(file, fn->result) == deferred)) return;
                functionBody(file, *fn, callable);
            }
            else if (const auto* vars = std::get_if<VariableDecl>(&syntax)) {
                for (std::size_t i = 0; i < vars->declarators.size(); ++i) {
                    const auto& item = vars->declarators[i];
                    if (item.comptimeParameters) continue;
                    auto declaredType = declarationType({file, id, i});
                    bind(item.name, declaredType);
                    if (body && scope(ast(file).decls[id.index].source).initialized.insert({file, id.index, i}).second && declaredType != deferred)
                        expression(file, item.initializer, declaredType);
                    if (body && item.name && result.table[declaredType].form != TypeForm::Mutable) {
                        const auto bits = this->record(file, item.initializer).constantBits;
                        if (bits) constantsByBinding[{current, {file, item.name->at.source.begin}}] = *bits;
                    }
                }
            }
            else if (const auto* fields = std::get_if<FieldDecl>(&syntax)) {
                for (const auto& field : fields->fields) {
                    auto fieldType = declarationType(ref);
                    bind(field.name, fieldType);
                    if (body && result.table.inferredArray(fieldType)) fail(field.at.source, "type.array-length", "A field needs a fixed array length.");
                    if (body && result.table[fieldType].form == TypeForm::Mutable) fail(field.at.source, "type.field-mutability", "A field takes its mutability from its containing place.");
                    if (body && field.initializer && fieldType != deferred) checkParameterDefault(file, *field.initializer, fieldType);
                }
            }
        }
    };
} // namespace AOO