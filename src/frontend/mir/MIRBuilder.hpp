#pragma once

#include <algorithm>
#include <map>
#include <ranges>
#include <utility>

#include "mir.hpp"
#include "resolve/NameIndex.hpp"

namespace AOO::Frontend::MIR {
    struct MIRBuilder {
    protected:
        const NameIndex& index;
        const Interner& names;
        const ProgramTypes& types;
        Program& program;
        const std::map<SemanticTypeID, Record>& records;
        std::vector<Diagnostic>& diagnostics;
        const AST& ast;
        const FileNames& resolved;
        const FunctionInstance* instance;
        const std::vector<TypedBinding>& bindings;
        Function fn;
        bool checkedArithmetic;
        bool recordImplicitCopies;
        bool definition;

        BlockID current = 0;

        std::map<std::size_t, LocalID> locals;
        std::map<std::pair<std::size_t, std::size_t>, LocalID> packLocals;
        ExpansionPath expansionPath;

        struct InExpansion {
            ExpansionPath& path;
            ExpansionPath saved;
            InExpansion(ExpansionPath& path, ExpansionPath next) : path(path), saved(std::exchange(path, std::move(next))) {}
            ~InExpansion() { path = std::move(saved); }
        };

        inline const TypedExpansion* currentExpansion() const {
            if (!instance && !expansionPath.empty()) {
                const auto found = types.fileExpansions.find({ast.file, expansionPath});
                if (found != types.fileExpansions.end()) return &found->second;
            }
            if (instance && !expansionPath.empty()) {
                const auto found = instance->expansions.find(expansionPath);
                if (found != instance->expansions.end()) return &found->second;
            }
            return nullptr;
        }

        std::vector<std::vector<LocalID>> scopes{{}};

        std::optional<std::size_t> expressionScope{};

        inline const TypedExpression& info(ExprID id) const {
            if (const auto* expanded = currentExpansion()) {
                const auto found = expanded->expressions.find(id.index);
                if (found != expanded->expressions.end()) return found->second;
            }
            if (instance) {
                const auto found = instance->expressions.find(id.index);
                if (found != instance->expressions.end()) return found->second;
                static const TypedExpression missing{};
                return missing;
            }
            return types.files.at(ast.file).expressions[id.index];
        }

        inline const TypedBinding* binding(SourceRange at) const {
            if (const auto* expanded = currentExpansion()) {
                const auto it = std::ranges::find_if(expanded->declarations, [&](const auto& b) { return b.site.begin == at.begin; });
                if (it != expanded->declarations.end()) return &*it;
            }
            const auto it = std::ranges::find_if(bindings, [&](const auto& b) { return b.site.begin == at.begin; });
            return it == bindings.end() ? nullptr : &*it;
        }

        inline std::optional<Place> bound(ExprID id, std::optional<std::size_t> packElement = {}) const {
            for (auto i : resolved.expressions[id.index]) {
                const auto& target = resolved.uses[i].target;
                if (target.binding && target.binding->file == ast.file) {
                    if (packElement) {
                        const auto packed = packLocals.find({target.binding->begin, *packElement});
                        if (packed != packLocals.end()) return root(packed->second);
                    }
                    auto found = locals.find(target.binding->begin);
                    if (found != locals.end()) return root(found->second);
                }
            }
            return {};
        }

        inline SemanticTypeID primitive(std::string name) const {
            return types.table.ids.at({TypeForm::Primitive, std::move(name)});
        }

        inline bool implicitDup(SemanticTypeID type) const {
            auto it = types.duplication.find(types.table.valueType(type));
            return it != types.duplication.end() && it->second == DupMode::Implicit;
        }

        inline bool marker(ExprID id, std::string_view op) const {
            const auto& s = ast.exprs[id.index].syntax;
            if (const auto* g = std::get_if<GroupExpr>(&s)) return marker(g->expression, op);
            if (const auto* p = std::get_if<PostfixExpr>(&s)) return op == "!" && names.text(p->operation) == op;
            if (const auto* p = std::get_if<PrefixExpr>(&s)) return op == "~" && names.text(p->operation) == op;
            return false;
        }

        inline void error(SourceRange at, std::string code, std::string message, std::string help = {}) {
            diagnostics.push_back({std::move(code), std::move(message), at, {}, DiagnosticSeverity::Error, {}, std::move(help)});
        }

        inline BlockID block() { fn.blocks.emplace_back(); return fn.blocks.size() - 1; }

        inline bool open() const { return !fn.blocks[current].exit; }

        inline void end(Exit exit) { if (open()) fn.blocks[current].exit = std::move(exit); }

        inline void jump(BlockID to, SourceRange at) { end({ExitKind::Jump, at, {to}}); }

        inline void emit(Instruction op) { if (open()) fn.blocks[current].instructions.push_back(std::move(op)); }

        inline Place root(LocalID id) const { return {id, fn.locals[id].type}; }

        inline Place project(Place base, Projection projection) {
            base.type = projection.type;
            base.path.push_back(std::move(projection));
            return base;
        }

        inline Place local(SemanticTypeID type, std::string name, SourceRange at, bool owned, bool temp, std::size_t scope) {
            const auto id = fn.locals.size();
            fn.locals.push_back({type, std::move(name), at, owned && types.table[type].name != "void", temp});
            fn.locals.back().depth = scope;
            fn.locals.back().writable = temp || types.table[type].form == TypeForm::Mutable;
            if (scope < scopes.size()) scopes[scope].push_back(id);
            const auto p = root(id);
            emit({InstructionKind::Live, p, at});
            return p;
        }

        inline Place temp(SemanticTypeID type, SourceRange at) { return local(type, {}, at, true, true, expressionScope.value_or(scopes.size() - 1)); }

        inline Place declare(const SpelledName& name, std::size_t scope, bool owned) {
            const auto* b = binding(name.at.source);
            auto p = local(b ? b->type : TypeTable::deferred, std::string(names.text(name.symbol)), name.at.source, owned, false, scope);
            locals[name.at.source.begin] = p.local;
            return p;
        }

        inline void cleanup(std::size_t depth, SourceRange at) {
            for (auto i = scopes.size(); i > depth; --i)
                for (auto id : std::views::reverse(scopes[i - 1])) {
                    if (fn.locals[id].owned) emit({InstructionKind::Destroy, root(id), at, "remaining"});
                    for (const auto& p : std::views::reverse(fn.locals[id].contract)) emit({InstructionKind::Destroy, p, at, "remaining"});
                    emit({InstructionKind::Dead, root(id), at});
                }
        }

        inline void pop(SourceRange at) { cleanup(scopes.size() - 1, at); scopes.pop_back(); }

        inline void suspend(Exit exit) {
            for (const auto& scope : scopes)
                exit.suspendedLocals.insert(exit.suspendedLocals.end(), scope.begin(), scope.end());
            end(std::move(exit));
        }

        inline Operand take(const Place& p) const {
            return {p, p.type.index > TypeTable::inferred.index && !implicitDup(p.type) ? Access::Move : Access::Read};
        }

        inline std::vector<Place> contract(const FunctionDecl* f, std::size_t slot, Place base, bool declaration = false) {
            std::vector<Place> parts;
            if (!f || !f->contracts || slot >= f->parameters.items.size()) return parts;
            const auto& parameter = f->parameters.items[slot];
            if (parameter.transfer || !parameter.name) return parts;
            std::map<std::vector<std::size_t>, Place> ordered;
            for (const auto& c : f->contracts->items) {
                if (c.path.size() < 2 || c.path.front().symbol != parameter.name->symbol) continue;
                auto p = base;
                std::vector<std::size_t> order;
                for (std::size_t i = 1; i < c.path.size(); ++i) {
                    const auto step = std::string(names.text(c.path[i].symbol));
                    const auto parent = types.table.valueType(p.type);
                    auto it = records.find(parent);
                    SemanticTypeID field{};
                    if (it != records.end()) {
                        auto found = std::ranges::find(it->second.fields, step, &Field::name);
                        if (found != it->second.fields.end()) field = found->type;
                        else if (declaration) error(c.path[i].at.source, "own.contract-field", "A partial void contract must name a field.");
                        order.push_back(found - it->second.fields.begin());
                        if (declaration && it->second.destructor)
                            error(c.at.source, "own.destructor-field", "Fields of a type with a destructor cannot be included in a void contract.");
                        if (
                            declaration
                            && types.table[parent].declaration
                            && !index.members.at(*types.table[parent].declaration).fieldVisible(c.path[i].symbol, c.at.source, names)
                        )
                            error(c.at.source, "own.contract-visibility", "This field is private at the contract declaration.");
                    } else order.push_back(c.path[i].symbol.index);
                    p = project(p, {ProjectionKind::Field, field, step});
                }
                if (
                    declaration
                    && std::ranges::any_of(
                        ordered,
                        [&](const auto& pair) {
                            auto n = std::min(order.size(), pair.first.size());
                            return std::equal(order.begin(), order.begin() + n, pair.first.begin());
                        }
                    )
                ) error(c.at.source, "own.contract-overlap", "The contract already includes this field.");
                ordered.emplace(std::move(order), std::move(p));
            }
            for (auto& [order, part] : ordered) parts.push_back(std::move(part));
            return parts;
        }

        inline void hold(const Place& p, std::size_t region, std::string mode, SourceRange at) {
            Instruction op{InstructionKind::Observe, p, at, std::move(mode)};
            op.region = region;
            emit(std::move(op));
        }

        inline void assign(Place p, std::string op, SourceRange at, std::vector<Operand> args = {}, std::optional<DeclarationRef> target = {}) {
            emit({InstructionKind::Assign, std::move(p), at, std::move(op), std::move(args), target});
        }

        inline Place value(SemanticTypeID type, std::string op, SourceRange at, std::vector<Operand> args = {}, std::optional<DeclarationRef> target = {}) {
            auto output = temp(type, at);
            assign(output, std::move(op), at, std::move(args), target);
            return output;
        }

        inline Place snapshot(Place src, SourceRange at, bool consume = false) {
            auto dst = temp(types.table.valueType(src.type), at);
            fn.locals[dst.local].owned = consume || implicitDup(src.type);
            assign(dst, consume ? "capture-value" : "read", at, {consume ? take(src) : Operand{src}});
            return dst;
        }

        inline void implicitCopy(ExprID id, const Place& source) {
            if (!recordImplicitCopies || info(id).category != ValueCategory::Place || !info(id).conversions.empty() || !implicitDup(source.type)) return;
            const auto& local = fn.locals[source.local];
            if (local.temporary && !local.global && source.path.empty()) return;
            program.implicitCopies[{ast.file, id.index}].insert(instance);
        }

        inline void check(std::string op, SourceRange at, std::vector<Operand> args, std::optional<SemanticTypeID> checkedType = {}) {
            const auto ok = block(), failure = block();
            fn.blocks[failure].exit = Exit{ExitKind::Panic, at, {}, {}, op};
            Exit exit{ExitKind::Check, at, {ok, failure}, std::move(args), std::move(op)};
            exit.checkedType = checkedType;
            end(std::move(exit));
            current = ok;
        }

        inline void arithmetic(const std::string& op, SemanticTypeID type, SourceRange at, const std::vector<Operand>& args) {
            if (!args.empty() && types.table[types.table.valueType(args.front().place.type)].form == TypeForm::Pointer) return;
            const auto& name = types.table[types.table.valueType(type)].name;
            if (!TypeTable::width(name) || name.front() == 'f') return;
            if (op == "/" || op == "%" || (checkedArithmetic && (op == "+" || op == "-" || op == "*" || op == "<<" || op == ">>" || op == "++" || op == "--")))
                check(op, at, args, type);
        }

    public:
        inline MIRBuilder(
            const NameIndex& index,
            const Interner& names,
            const ProgramTypes& types,
            const FileNames& resolved,
            DeclarationRef ref,
            std::optional<std::size_t> specialization,
            Options options,
            Program& program,
            bool definition = false
        ) :
            index(index),
            names(names),
            types(types),
            program(program),
            records(program.records),
            diagnostics(program.diagnostics),
            ast(index.files.at(ref.file)->ast),
            resolved(resolved),
            instance(specialization ? &types.instances[*specialization] : nullptr),
            bindings(instance ? instance->declarations : types.files.at(ref.file).declarations),
            fn{ref, {}, specialization, {}},
            checkedArithmetic(options.checkWrappable),
            recordImplicitCopies(options.recordImplicitCopies),
            definition(definition)
        {}
    };
} // namespace AOO::Frontend::MIR