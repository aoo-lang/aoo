#pragma once

#include <algorithm>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <utility>

#include "analysis.hpp"
#include "mir.hpp"
#include "resolve/NameIndex.hpp"
#include "syntax/generators.hpp"

namespace AOO::MIR {
    struct Lowerer {
    private:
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
        InitializationAnalysis::State incoming;
        BlockID current = 0;
        std::size_t nextRegion = 0;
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
            if (instance && !expansionPath.empty()) {
                const auto found = instance->expansions.find(expansionPath);
                if (found != instance->expansions.end()) return &found->second;
            }
            return nullptr;
        }
        std::vector<std::vector<LocalID>> scopes{{}};
        struct Control {
            ControlTarget target;
            BlockID done;
            std::optional<BlockID> step;
            std::size_t depth;
            std::optional<Place> result;
        };
        std::vector<Control> controls;
        Place resultSlot{};
        std::optional<std::size_t> expressionScope{};
        std::optional<ExprID> inlineIterator{};
        inline const TypedExpression& info(ExprID id) const {
            if (instance) {
                if (const auto* expanded = currentExpansion()) {
                    const auto found = expanded->expressions.find(id.index);
                    if (found != expanded->expressions.end()) return found->second;
                }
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
            if (!f || !f->contracts || slot >= f->parameters.items.size() || !f->parameters.items[slot].name) return parts;
            std::map<std::vector<std::size_t>, Place> ordered;
            for (const auto& c : f->contracts->items) {
                if (c.path.size() < 2 || c.path.front().symbol != f->parameters.items[slot].name->symbol) continue;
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
        inline Place consumed(ExprID id) {
            auto p = expression(id);
            implicitCopy(id, p);
            return p;
        }
        inline Place captured(ExprID id, bool consume = false) {
            auto p = consume ? consumed(id) : expression(id);
            return snapshot(std::move(p), ast.exprs[id.index].source, consume);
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
        inline Place expression(ExprID id) {
            const auto& typed = info(id);
            if (typed.type.index <= TypeTable::inferred.index) fn.complete = false;
            const auto at = ast.exprs[id.index].source;
            if (typed.type == TypeTable::error || (definition && typed.type.index <= TypeTable::inferred.index)
                || index.files.at(ast.file)->hasError(at)) {
                fn.complete = false;
                return value(TypeTable::error, "invalid", at);
            }
            auto p = lower(id);
            if (typed.instance && open() && !fn.blocks[current].instructions.empty()) {
                auto& op = fn.blocks[current].instructions.back();
                if (op.kind == InstructionKind::Assign && op.place.local == p.local && op.operation.starts_with("symbol.")) op.instance = typed.instance;
            }
            return convert(std::move(p), at, typed.conversions);
        }
        inline Place convert(Place p, SourceRange at, const std::vector<ImplicitConversion>& conversions) {
            for (auto conversion : conversions)
                p = value(conversion.target, std::string(conversion.kind), at, {take(p)});
            return p;
        }
        inline std::optional<std::size_t> operatorInstance(DeclarationRef ref, SemanticTypeID owner) const {
            const auto found = types.operatorInstances.find({ref.file, ref.declaration.index, types.table.valueType(owner)});
            return found == types.operatorInstances.end() ? std::nullopt : std::optional{found->second};
        }

        inline Place operatorCall(
            DeclarationRef ref,
            SemanticTypeID type,
            SourceRange at,
            std::vector<Operand> operands,
            std::optional<std::size_t> specialized = {},
            bool inlineFrame = false
        ) {
            const auto& op = std::get<OperatorDecl>(index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax);
            const auto receiver = op.parameters.items.front().receiver ? 0u : 1u;
            const auto base = operands.at(receiver).place;
            if (op.parameters.items[receiver].mutableReceiver) emit({InstructionKind::Observe, base, at, "grant"});
            if (!specialized) specialized = operatorInstance(ref, base.type);
            const auto ordinary = types.operatorSignatures.find({ref.file, ref.declaration.index});
            if (!specialized && (!op.body || ordinary == types.operatorSignatures.end())) {
                fn.complete = false;
                return temp(type, at);
            }
            const auto signature = specialized ? types.instances[*specialized].signature : ordinary->second;
            type = types.table[signature].parts.front();
            auto output = temp(type, at);
            const auto next = block();
            Exit exit{ExitKind::Call, at, {next}, std::move(operands), "operator", output, signature, ref, specialized};
            exit.inlineFrame = inlineFrame;
            end(std::move(exit));
            current = next;
            if (!op.parameters.items[receiver].transfer && (types.table[type].form == TypeForm::Iterator || types.table[type].form == TypeForm::Slice))
                emit({InstructionKind::Observe, output, at, "frame-address", {{base}}});
            return output;
        }

        inline Place builtinIterator(SemanticTypeID type, Place source, SourceRange at, bool inlineFrame) {
            auto iterator = temp(type, at);
            Instruction creation{InstructionKind::Assign, iterator, at, "iterator", {{source}}};
            creation.inlineFrame = inlineFrame;
            emit(std::move(creation));
            return iterator;
        }

        inline Place iteratorArgument(ExprID id, bool frame) {
            auto direct = id;
            while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[direct.index].syntax)) direct = group->expression;
            const auto saved = std::exchange(inlineIterator, frame ? std::optional{direct} : std::nullopt);
            auto p = expression(id);
            inlineIterator = saved;
            return p;
        }

        inline Place condition(ExprID id) {
            auto p = expression(id);
            if (auto target = info(id).condition)
                return operatorCall(*target, primitive("bool"), ast.exprs[id.index].source, {{p}}, info(id).conditionInstance);
            return p;
        }
        inline void branch(Place p, BlockID yes, BlockID no, SourceRange at, std::optional<std::uint64_t> constant = {}) {
            if (constant) jump(*constant ? yes : no, at);
            else end({ExitKind::Branch, at, {yes, no}, {{p}}});
        }
        inline Place stringLiteral(SemanticTypeID type, SourceRange at, const std::vector<std::uint32_t>& units) {
            auto p = temp(type, at);
            Instruction op{InstructionKind::Assign, p, at, "string-literal"};
            op.stringUnits = units;
            emit(std::move(op));
            return p;
        }
        inline Place globalPlace(DeclarationRef target, SemanticTypeID type, SourceRange at) {
            auto p = temp(type, at);
            fn.locals[p.local].owned = false;
            fn.locals[p.local].global = target;
            fn.locals[p.local].depth = 0;
            const auto& vars = std::get<VariableDecl>(index.files.at(target.file)->ast.decls[target.declaration.index].syntax);
            const auto& item = vars.declarators[target.declarator];
            const auto& decls = types.files.at(target.file).declarations;
            auto b = std::ranges::find_if(decls, [&](const auto& d) { return item.name && d.site.begin == item.name->at.source.begin; });
            if (item.name) fn.locals[p.local].name = names.text(item.name->symbol);
            fn.locals[p.local].writable = b != decls.end() && types.table[b->type].form == TypeForm::Mutable;
            assign(p, "global-place", at, {}, target);
            return p;
        }
        inline Place fold(ExprID id, const FoldExpr& syntax) {
            const auto at = ast.exprs[id.index].source;
            const auto& checked = info(id);
            const auto* operand = std::get_if<ExprID>(&syntax.operand);
            const auto& paths = checked.foldPatterns;
            if (!operand || paths.empty()) {
                fn.complete = false;
                return value(checked.type, "deferred", at);
            }
            if (paths.size() == 1) {
                InExpansion frame(expansionPath, paths.front());
                return expression(*operand);
            }
            const std::string op(names.text(syntax.operation));
            if (op == "&&" || op == "||") {
                auto result = temp(checked.type, at);
                const auto skip = block(), done = block();
                for (std::size_t i = 0; i < paths.size(); ++i) {
                    InExpansion frame(expansionPath, paths[i]);
                    auto part = condition(*operand);
                    if (i + 1 == paths.size()) {
                        assign(result, "condition", at, {{part}});
                        jump(done, at);
                    } else {
                        const auto& typed = info(*operand);
                        if (typed.constantBits && !typed.condition) {
                            if ((*typed.constantBits != 0) != (op == "&&")) {
                                jump(skip, at);
                                break;
                            }
                        } else {
                            const auto next = block();
                            branch(part, op == "&&" ? next : skip, op == "&&" ? skip : next, at);
                            current = next;
                        }
                    }
                }
                current = skip;
                assign(result, op == "&&" ? "false" : "true", at);
                jump(done, at);
                current = done;
                return result;
            }
            Place accumulated;
            for (std::size_t i = 1; i < paths.size(); ++i) {
                InExpansion frame(expansionPath, paths[i]);
                const auto& step = info(id);
                {
                    InExpansion leftFrame(expansionPath, paths[i - 1]);
                    if (i == 1) accumulated = step.target ? expression(*operand) : captured(*operand);
                    else accumulated = convert(std::move(accumulated), at, info(id).conversions);
                }
                auto right = step.target ? expression(*operand) : captured(*operand);
                if (step.target) accumulated = operatorCall(*step.target, step.type, at, {{accumulated}, {right}}, step.instance);
                else {
                    arithmetic(op, step.type, at, {{accumulated}, {right}});
                    accumulated = value(step.type, op, at, {{accumulated}, {right}});
                }
            }
            return accumulated;
        }

        inline Place lower(ExprID id) {
            const auto& node = ast.exprs[id.index];
            const auto at = node.source;
            const auto& s = node.syntax;
            const auto& t = info(id);
            const auto type = t.type;
            if (t.layoutType) {
                auto p = temp(type, at);
                Instruction query{InstructionKind::Assign, p, at, std::string(t.builtin)};
                query.layoutType = t.layoutType;
                emit(std::move(query));
                return p;
            }
            if (const auto* query = std::get_if<TraitQueryExpr>(&s); query && t.constantBits) {
                if (const auto* operand = std::get_if<ExprID>(&query->subject); operand && info(*operand).type != TypeTable::deferred) expression(*operand);
                return value(type, *t.constantBits ? "true" : "false", at);
            }
            if ((t.numericLiteral || (std::holds_alternative<PathExpr>(s) && !t.target)) && t.constantBits) return value(type, "bits." + std::to_string(*t.constantBits), at);
            if (t.stringUnits) return stringLiteral(type, at, *t.stringUnits);
            if (t.builtin == "comptime-value" && t.constantBits) return value(type, "bits." + std::to_string(*t.constantBits), at);
            if (t.builtin == "comptime-value" && t.constantValue) return value(type, "comptime." + std::to_string(t.constantValue->index), at);
            if ((t.builtin == "fromBits" || t.builtin == "toBits") && std::holds_alternative<PathExpr>(s) && t.constantValue)
                return value(type, "comptime." + std::to_string(t.constantValue->index), at);
            if (const auto* g = std::get_if<GroupExpr>(&s)) return expression(g->expression);
            if (
                t.target
                && (std::holds_alternative<NameExpr>(s) || std::holds_alternative<PathExpr>(s))
                && std::holds_alternative<VariableDecl>(index.files.at(t.target->file)->ast.decls[t.target->declaration.index].syntax)
            ) {
                return globalPlace(*t.target, type, at);
            }
            if (const auto* n = std::get_if<NameExpr>(&s)) {
                if (auto p = bound(id, t.packElement)) return *p;
                return value(type, n->name ? "symbol." + std::string(names.text(n->name->symbol)) : "symbol", at, {}, t.target);
            }
            if (const auto* l = std::get_if<LiteralExpr>(&s)) {
                if (auto p = bound(id)) return *p;
                if (t.constantBits) return value(type, "bits." + std::to_string(*t.constantBits), at);
                return value(type, std::string(names.text(l->spelling)), at);
            }
            if (const auto* m = std::get_if<MemberExpr>(&s)) {
                auto base = expression(t.traitReceiver.value_or(m->operand));
                if (m->dereference) base = dereference(base, at);
                if (m->handle) return value(type, "member-handle", at, {{base}, {expression(*m->handle)}});
                const auto field = m->member.name ? std::string(names.text(m->member.name->symbol)) : std::string{};
                if (!t.receiver.empty()) return value(type, "bound-method", at, {{base, Access::Address}}, t.target);
                const auto payload = t.target && std::holds_alternative<EnumDecl>(index.files.at(t.target->file)->ast.decls[t.target->declaration.index].syntax);
                Projection projection{payload ? ProjectionKind::Payload : ProjectionKind::Field, type, field};
                projection.dispatchSlot = t.dispatchSlot;
                return project(base, std::move(projection));
            }
            if (const auto* i = std::get_if<IndexExpr>(&s)) {
                if (t.packElement) if (auto p = bound(i->operand, t.packElement)) return *p;
                auto base = expression(i->operand);
                const auto& shape = types.table[types.table.valueType(base.type)];
                if (shape.form == TypeForm::Slice || shape.form == TypeForm::Pointer) base = snapshot(base, at);
                auto idx = captured(i->index);
                if (t.target) {
                    if (t.rangeType != TypeTable::deferred) {
                        const auto usize = primitive("usize");
                        const auto& range = types.table[idx.type];
                        if (range.parts.empty()) { fn.complete = false; return temp(type, at); }
                        auto bound = [&](std::string field) {
                            auto p = project(idx, {ProjectionKind::Field, range.parts.front(), std::move(field)});
                            return value(usize, "widen", at, {{p}});
                        };
                        const auto first = bound("start");
                        Place last{};
                        if (t.sliceLength) {
                            last = temp(usize, at);
                            const auto next = block();
                            const auto sig = t.lengthInstance ?
                                types.instances[*t.lengthInstance].signature
                                : types.table.ids.at({TypeForm::Closure, {}, {usize, types.table.valueType(base.type)}, {false}});
                            end({ExitKind::Call, at, {next}, {{base}}, "method", last, sig, t.sliceLength, t.lengthInstance});
                            current = next;
                        }
                        else {
                            last = bound("end");
                            if (range.form == TypeForm::InclusiveRange) {
                                const auto one = value(usize, "bits.1", at);
                                check("+", at, {{last}, {one}}, usize);
                                last = value(usize, "+", at, {{last}, {one}});
                            }
                        }
                        idx = value(t.rangeType, "range", at, {{first}, {last}});
                    }
                    auto result = operatorCall(*t.target, type, at, {{base}, {idx}}, t.instance);
                    const auto& returned = types.table[result.type];
                    return returned.form == TypeForm::Pointer ? project(result, {ProjectionKind::Dereference, returned.parts.front()}) : result;
                }
                const auto form = types.table[idx.type].form;
                const bool slice = i->slice || std::holds_alternative<RangeExpr>(ast.exprs[i->index.index].syntax) || form == TypeForm::Range || form == TypeForm::InclusiveRange;
                if (shape.form == TypeForm::Array || shape.form == TypeForm::Slice)
                    check(slice ? "slice-bounds" : "index-bounds", at, {{base, Access::Address}, {idx}});
                if (slice) return value(type, "slice", at, {{base, Access::Address}, {idx}});
                if (shape.form == TypeForm::Slice || shape.form == TypeForm::Pointer)
                    base = project(base, {ProjectionKind::Dereference, shape.parts.front()});
                return project(base, {ProjectionKind::Element, type, {}, idx.local, info(i->index).constantBits});
            }
            if (const auto* p = std::get_if<PrefixExpr>(&s)) {
                const std::string op(names.text(p->operation));
                auto arg = op == "!" && info(p->operand).condition ? condition(p->operand) : expression(p->operand);
                if (op == "*") return dereference(arg, at);
                if (op == "~") {
                    if (types.table[type].name != "void" && type != TypeTable::deferred)
                        return value(type, "move", at, {{arg, Access::Move}});
                    emit({InstructionKind::Destroy, arg, at, "explicit"});
                    emit({InstructionKind::Void, arg, at});
                    return value(type, "unit", at);
                }
                if (t.target) return operatorCall(*t.target, type, at, {{arg}}, t.instance);
                if (op == "dup" && types.duplication.contains(types.table.valueType(arg.type)) && types.duplication.at(types.table.valueType(arg.type)) == DupMode::Disabled)
                    error(at, "own.disabled-dup", "This type has `dup` disabled.");
                if (op == "-") arithmetic(op, type, at, {{arg}});
                return value(type, op, at, {{arg}});
            }
            if (const auto* p = std::get_if<PostfixExpr>(&s)) {
                auto arg = expression(p->operand);
                const std::string op(names.text(p->operation));
                if (op == "!") {
                    emit({InstructionKind::Observe, arg, at, "grant"});
                    return arg;
                }
                if (op == "++" || op == "--") {
                    if (t.target) return operatorCall(*t.target, type, at, {{arg, Access::Address}}, t.instance);
                    emit({InstructionKind::Observe, arg, at, "mutate"});
                    arithmetic(op, arg.type, at, {{arg}});
                    assign(arg, op, at, {{arg}});
                    return value(type, "unit", at);
                }
                return value(type, op, at, {{arg}});
            }
            if (const auto* expanded = std::get_if<FoldExpr>(&s)) return fold(id, *expanded);
            if (const auto* b = std::get_if<BinaryExpr>(&s)) {
                const std::string op(names.text(b->operation));
                if (op == "&&" || op == "||") {
                    auto result = temp(type, at);
                    auto lhs = condition(b->left);
                    const auto rhs = block(), skip = block(), done = block();
                    branch(lhs, op == "&&" ? rhs : skip, op == "&&" ? skip : rhs, at, info(b->left).constantBits);
                    current = skip;
                    assign(result, op == "&&" ? "false" : "true", at);
                    jump(done, at);
                    current = rhs;
                    assign(result, "condition", at, {{condition(b->right)}});
                    jump(done, at);
                    current = done;
                    return result;
                }
                if (t.target) return operatorCall(*t.target, type, at, {{expression(b->left)}, {expression(b->right)}}, t.instance);
                const auto left = captured(b->left), right = captured(b->right);
                arithmetic(op, type, at, {{left}, {right}});
                return value(type, op, at, {{left}, {right}});
            }
            if (const auto* a = std::get_if<AssignmentExpr>(&s)) {
                auto dst = expression(a->left);
                const auto op = std::string(names.text(a->operation));
                auto src = expression(a->right);
                if (op == "=" || op == ":=") {
                    if (op == ":=" && !indirect(src) && !indirect(dst)) error(at, "own.transfer-place", "A transfer needs an indirect source or destination.", "Use `=` here.");
                    const auto& target = fn.locals[dst.local];
                    const bool same = dst.path.empty()
                        && src.path.empty()
                        && (dst.local == src.local || (target.global && target.global == fn.locals[src.local].global));
                    if (same && op == "=") {
                        emit({InstructionKind::Observe, dst, at, "self-assignment", {{src}}});
                    } else {
                        emit({InstructionKind::Observe, dst, at, op == ":=" ? "transfer-destination" : "write-destination"});
                        if (op == ":=" && indirect(src)) src = value(src.type, "move", at, {{src, Access::Transfer}});
                        else {
                            implicitCopy(a->right, src);
                            src = snapshot(src, at, true);
                        }
                        if (op == "=") emit({InstructionKind::Destroy, dst, at, "overwrite"});
                        assign(dst, "copy", at, {take(src)});
                    }
                } else {
                    const auto operation = op.substr(0, op.size() - 1);
                    emit({InstructionKind::Observe, dst, at, "mutate"});
                    if (t.target) {
                        auto computed = operatorCall(*t.target, dst.type, at, {{dst}, {src}}, t.instance);
                        emit({InstructionKind::Destroy, dst, at, "overwrite"});
                        assign(dst, "copy", at, {take(computed)});
                    }
                    else {
                        arithmetic(operation, dst.type, at, {{dst}, {src}});
                        assign(dst, operation, at, {{dst}, {src}});
                    }
                }
                return value(type, "unit", at);
            }
            if (const auto* c = std::get_if<CallExpr>(&s)) return call(id, *c);
            if (const auto* c = std::get_if<ComparisonExpr>(&s)) {
                if (t.builtin == "type-comparison") {
                    if (t.constantBits) return value(type, *t.constantBits ? "true" : "false", at);
                    fn.complete = false;
                    return value(type, "deferred", at);
                }
                std::vector<Operand> args;
                for (auto side : {c->left, c->right}) if (const auto* e = std::get_if<ExprID>(&side)) args.push_back({t.target ? expression(*e) : captured(*e)});
                if (t.target) {
                    const auto ordered = [&](bool reversed) {
                        return reversed ? std::vector<Operand>{args[1], args[0]} : args;
                    };
                    auto result = operatorCall(*t.target, type, at, ordered(t.comparisonReversed), t.instance);
                    if (names.text(c->operation) == "!=") return value(type, "!", at, {{result}});
                    if (t.equalityOperator || t.builtin == "inclusive-comparison") {
                        const auto equal = block(), done = block();
                        branch(result, done, equal, at);
                        current = equal;
                        if (const auto& conversion = t.equalityConversion) {
                            auto& operand = args[conversion->right ? 1 : 0].place;
                            operand = convert(std::move(operand), at, conversion->steps);
                        }
                        auto second = t.equalityOperator ?
                            operatorCall(*t.equalityOperator, type, at, ordered(t.equalityReversed), t.equalityInstance)
                            : value(type, "==", at, std::move(args));
                        assign(result, "copy", at, {{second}});
                        jump(done, at);
                        current = done;
                    }
                    return result;
                }
                if (t.constantBits) return value(type, *t.constantBits ? "true" : "false", at);
                return value(type, std::string(names.text(c->operation)), at, std::move(args));
            }
            if (const auto* r = std::get_if<RangeExpr>(&s)) {
                std::vector<Operand> args;
                if (r->first) args.push_back({captured(*r->first)});
                if (r->last) args.push_back({captured(*r->last)});
                std::string op = r->inclusive ? "range-inclusive" : "range";
                if (!r->first) op += "-open-start";
                if (!r->last) op += "-open-end";
                return value(type, op, at, std::move(args));
            }
            if (const auto* c = std::get_if<ConversionExpr>(&s)) {
                const auto arg = take(expression(c->operand));
                return t.target ? operatorCall(*t.target, type, at, {arg}, t.instance) : value(type, "as", at, {arg});
            }
            if (const auto* i = std::get_if<IterationExpr>(&s)) {
                auto p = expression(i->operand);
                if (types.table[types.table.valueType(p.type)].form == TypeForm::Iterator) return value(type, "move", at, {take(p)});
                if (auto target = info(i->operand).iterationOperator)
                    return operatorCall(*target, type, at, {{p}}, info(i->operand).iterationInstance, inlineIterator == id);
                return builtinIterator(type, p, at, inlineIterator == id);
            }
            if (const auto* c = std::get_if<ConstructionExpr>(&s)) return aggregate(c->initializer, type);
            if (std::holds_alternative<InitializerExpr>(s)) return aggregate(id, type);
            if (const auto* p = std::get_if<PathExpr>(&s)) {
                const auto name = p->segment.name ? std::string(names.text(p->segment.name->symbol)) : "path";
                return value(type, "symbol." + name, at, {}, t.target);
            }

            if (t.selectedBranch) return expression(*t.selectedBranch);
            if (const auto* c = std::get_if<IfExpr>(&s)) return conditional(id, c->head, c->thenBranch, c->otherwise);
            if (const auto* m = std::get_if<MatchExpr>(&s)) {
                const bool grants = marker(m->scrutinee, "!");
                if (grants && std::ranges::none_of(t.patterns, [](const auto& pattern) { return pattern.binding.has_value(); }))
                    error(at, "own.match-grant", "A mutable match needs a payload binding.");
                if (marker(m->scrutinee, "~")) {
                    auto subject = m->scrutinee;
                    while (const auto* g = std::get_if<GroupExpr>(&ast.exprs[subject.index].syntax)) subject = g->expression;
                    if (marker(std::get<PrefixExpr>(ast.exprs[subject.index].syntax).operand, "!"))
                        error(at, "own.match-grant", "A consuming match cannot grant mutable access.");
                }
                return match(id, expression(m->scrutinee), m->body, marker(m->scrutinee, "~") || info(m->scrutinee).category == ValueCategory::Prvalue, grants);
            }
            if (const auto* u = std::get_if<UnwrapExpr>(&s)) return unwrap(id, *u);
            if (const auto* lambda = std::get_if<LambdaExpr>(&s); lambda && type != TypeTable::deferred) {
                std::vector<Operand> inputs;
                for (const auto& c : lambda->captures.items) {
                    if (c.initializer) inputs.push_back(take(captured(*c.initializer, true)));
                    else if (c.name) {
                        // Shorthand capture sources are recorded separately from primary names.
                        const auto entry = std::ranges::find_if(resolved.uses, [&](const auto& use) {
                            return use.node == ASTRef{id} && use.range.begin == c.name->at.source.begin;
                        });
                        if (entry == resolved.uses.end()) continue;
                        if (entry->target.binding && entry->target.binding->file == ast.file) {
                            const auto found = locals.find(entry->target.binding->begin);
                            if (found != locals.end()) {
                                inputs.push_back(take(snapshot(root(found->second), c.at.source, true)));
                                continue;
                            }
                        }
                        if (entry->target.identity) {
                            const auto* ref = std::get_if<DeclarationRef>(&*entry->target.identity);
                            const auto* capture = binding(c.name->at.source);
                            if (ref && capture && std::holds_alternative<VariableDecl>(
                                index.files.at(ref->file)->ast.decls[ref->declaration.index].syntax))
                                inputs.push_back(take(snapshot(globalPlace(*ref, capture->type, c.at.source), c.at.source, true)));
                        }
                    }
                }
                if (inputs.size() != lambda->captures.items.size()) fn.complete = false;
                return value(type, "lambda." + std::to_string(id.index), at, std::move(inputs));
            }
            if (t.constantBits) return value(type, std::to_string(*t.constantBits), at);
            fn.complete = false;
            return value(type, "deferred", at);
        }
        inline Place dereference(Place p, SourceRange at) {
            p = snapshot(p, at);
            const auto& shape = types.table[types.table.valueType(p.type)];
            return project(p, {ProjectionKind::Dereference, shape.parts.empty() ? TypeTable::deferred : shape.parts.front()});
        }
        inline Place defaultValue(DeclarationRef ref, ExprID id, SemanticTypeID type, SourceRange at, std::optional<std::size_t> specialization = {}) {
            const auto& t = specialization && types.instances[*specialization].expressions.contains(id.index) ?
                types.instances[*specialization].expressions.at(id.index)
                : types.files.at(ref.file).expressions[id.index];
            const auto& node = index.files.at(ref.file)->ast.exprs[id.index];
            if (t.stringUnits) return stringLiteral(type, at, *t.stringUnits);
            if (t.constantBits) return value(type, "bits." + std::to_string(types.table.convertBits(*t.constantBits, t.type, type)), at);
            if (t.constantValue) return value(type, "comptime." + std::to_string(t.constantValue->index), at);
            if (const auto* lit = std::get_if<LiteralExpr>(&node.syntax)) return value(type, std::string(names.text(lit->spelling)), at);
            auto p = temp(type, at);
            Instruction op{InstructionKind::Assign, p, at, "constant", {}, ref};
            op.constant = std::pair{ref.file, id};
            emit(std::move(op));
            return p;
        }
        inline Place aggregate(ExprID id, SemanticTypeID type) {
            const auto at = ast.exprs[id.index].source;
            const auto* init = std::get_if<InitializerExpr>(&ast.exprs[id.index].syntax);
            if (!init) return expression(id);
            std::vector<Operand> values;
            std::string op = "aggregate";
            std::map<std::size_t, std::uint64_t> repeats;
            std::set<std::string_view> supplied;
            const auto& shape = types.table[types.table.valueType(type)];
            const auto members = shape.declaration ? index.members.find(*shape.declaration) : index.members.end();
            for (const auto& item : init->items)
                if (item.field) supplied.insert(names.text(item.field->symbol));
            std::vector<std::pair<InitializerItem, ExpansionPath>> ordinary;
            if (!info(id).initializers)
                for (const auto& item : init->items) ordinary.emplace_back(item, expansionPath);
            const auto& items = info(id).initializers ? *info(id).initializers : ordinary;
            const auto lastSpread = std::ranges::find_if(items | std::views::reverse, [](const auto& item) { return item.first.spread; });
            std::uint64_t explicitCount = 0, position = 0;
            for (const auto& [item, path] : items) if (!item.spread) {
                InExpansion frame(expansionPath, path);
                explicitCount += item.repeat ? info(*item.repeat).constantBits.value_or(1) : 1;
            }
            bool spread = false;
            for (const auto& [item, path] : items) {
                InExpansion frame(expansionPath, path);
                const auto start = position;
                if (!item.spread) position += item.repeat ? info(*item.repeat).constantBits.value_or(1) : 1;
                if (item.spread && item.value && members != index.members.end()) {
                    spread = true;
                    auto src = expression(*item.value);
                    if (&item != &lastSpread->first) continue;
                    // The MIR record already has the field types of this instance.
                    const auto record = records.find(types.table.valueType(type));
                    if (record == records.end()) {
                        fn.complete = false;
                        continue;
                    }
                    const auto& fields = record->second.fields;
                    const auto length = fields.size();
                    if (!init->named && length >= explicitCount) position += length - explicitCount;
                    for (std::size_t i = 0; i < length; ++i) {
                        if (!init->named && (i < start || i >= position)) continue;
                        const auto& name = fields[i].name;
                        if (supplied.contains(name)) continue;
                        auto part = project(src, {ProjectionKind::Field, fields[i].type, name});
                        auto captured = snapshot(part, item.at.source, true);
                        values.push_back(take(captured));
                        op += "." + name;
                    }
                    continue;
                }
                if (item.spread && item.value && shape.form == TypeForm::Array && shape.length && *shape.length >= explicitCount) {
                    auto src = expression(*item.value);
                    position += *shape.length - explicitCount;
                    if (position > start) {
                        auto part = project(src, {ProjectionKind::Element, shape.parts.front(), {}, {}, start, position});
                        auto chunk = temp(type, item.at.source);
                        assign(chunk, "array-expansion", item.at.source, {take(part)});
                        values.push_back(take(chunk));
                        op += ".spread-" + std::to_string(start) + "-" + std::to_string(position);
                    }
                    continue;
                }
                if (!item.value && item.field && !item.useDefault) {
                    const auto at = item.field->at.source;
                    const auto& shorthands = info(id).shorthands;
                    const auto shorthand = std::ranges::find(shorthands, at.begin, &std::pair<std::size_t, TypedShorthand>::first);
                    if (shorthand == shorthands.end()) continue;
                    const auto& entry = resolved.uses[shorthand->second.use];
                    if (!entry.target.binding) continue;
                    const auto location = *entry.target.binding;
                    const auto found = locals.find(location.begin);
                    Place p;
                    if (location.file == ast.file && found != locals.end()) p = root(found->second);
                    else if (const auto* ref = entry.target.identity ? std::get_if<DeclarationRef>(&*entry.target.identity) : nullptr)
                        p = globalPlace(*ref, shorthand->second.type, at);
                    else continue;
                    p = convert(std::move(p), at, shorthand->second.conversions);
                    op += "." + std::string(names.text(item.field->symbol));
                    values.push_back(take(snapshot(p, item.at.source, true)));
                }
                if (!item.value) continue;
                auto p = item.spread ? snapshot(expression(*item.value), ast.exprs[item.value->index].source, true) : captured(*item.value, true);
                values.push_back(take(p));
                op += item.field ? "." + std::string(names.text(item.field->symbol)) : ".item";
                if (item.spread) { op += "-spread"; spread = true; }
                if (item.repeat) {
                    op += "-repeat";
                    if (auto count = info(*item.repeat).constantBits) repeats.emplace(values.size(), *count);
                    values.push_back({captured(*item.repeat)});
                }
            }
            if (!spread && members != index.members.end()) {
                for (std::size_t i = 0; i < members->second.fields.size(); ++i) {
                    auto ref = members->second.fields[i];
                    const auto& field = std::get<FieldDecl>(index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax).fields[ref.declarator];
                    if (!field.name) continue;
                    const bool requestsDefault = std::ranges::any_of(
                        init->items,
                        [&](const auto& item) {
                            return item.field && item.field->symbol == field.name->symbol && item.useDefault;
                        }
                    );
                    if (
                        (!requestsDefault && supplied.contains(names.text(field.name->symbol)))
                        || (!init->named && i < items.size() && !items[i].first.useDefault)
                    ) continue;
                    if (!field.initializer) continue;
                    const auto init = *field.initializer;
                    const auto found = types.fieldDefaultInstances.find({types.table.valueType(type), ref.file, init.index});
                    const auto specialized = found == types.fieldDefaultInstances.end() ? std::nullopt : std::optional{found->second};
                    const auto element = specialized ? types.instances[*specialized].signature : types.files.at(ref.file).expressions[init.index].type;
                    auto p = defaultValue(ref, init, element, at, specialized);
                    op += "." + std::string(names.text(field.name->symbol));
                    values.push_back(take(p));
                }
            }
            auto result = value(type, std::move(op), at, std::move(values));
            if (open()) fn.blocks[current].instructions.back().repeatCounts = std::move(repeats);
            return result;
        }
        inline Place call(ExprID id, const CallExpr& call) {
            const auto at = ast.exprs[id.index].source;
            const auto& t = info(id);
            if (t.builtin == "enum-tag") return value(t.type, "enum-tag", at, {{expression(*call.arguments.items.front().value)}});
            if (t.builtin == "wrapping" && !call.arguments.items.empty() && call.arguments.items.front().value) {
                const auto saved = std::exchange(checkedArithmetic, false);
                auto result = expression(*call.arguments.items.front().value);
                checkedArithmetic = saved;
                return result;
            }
            auto calleeID = call.callee;
            while (const auto* g = std::get_if<GroupExpr>(&ast.exprs[calleeID.index].syntax)) calleeID = g->expression;
            if (t.builtin == "fromBits" || t.builtin == "toBits") {
                if (const auto* receiver = std::get_if<MemberExpr>(&ast.exprs[calleeID.index].syntax)) {
                    auto input = expression(receiver->operand);
                    if (receiver->dereference) input = dereference(input, at);
                    if (marker(receiver->operand, "!"))
                        error(at, "own.receiver-marker", "A method receiver cannot be marked with `!`.", "Call the method directly on its receiver.");
                    return value(t.type, "bitcast", at, {{input}});
                }
                const auto& arg = t.arguments->front();
                InExpansion frame(expansionPath, arg.expansion);
                auto input = expression(arg.value);
                if (info(arg.value).category == ValueCategory::Place && marker(arg.value, "!"))
                    error(arg.source, "own.view-marker", "This parameter takes an immutable view.", "Remove `!`.");
                return value(t.type, "bitcast", at, {{input}});
            }
            const auto& callee = info(calleeID);
            if (t.builtin == "condition" && !call.arguments.items.empty() && call.arguments.items.front().value)
                return value(t.type, "condition", at, {{expression(*call.arguments.items.front().value)}});
            const auto& sig = types.table[callee.type];
            if (sig.form == TypeForm::Iterator) {
                auto p = expression(calleeID);
                emit({InstructionKind::Observe, p, at, "resume"});
                auto result = temp(t.type, at);
                const auto next = block();
                end({ExitKind::Call, at, {next}, {{p, Access::Address}}, "iterator-resume", result, callee.type});
                current = next;
                return result;
            }
            const bool callable = sig.form == TypeForm::Function || sig.form == TypeForm::Closure;
            const auto* declaration = t.target ? &index.files.at(t.target->file)->ast.decls[t.target->declaration.index].syntax : nullptr;
            const auto* target = declaration ? std::get_if<FunctionDecl>(declaration) : nullptr;
            const bool cCall = target && index.cImports.external(*t.target);
            const bool variant = declaration && std::holds_alternative<EnumDecl>(*declaration);
            const bool qualifiedOperator = declaration && std::holds_alternative<OperatorDecl>(*declaration);
            const auto* member = std::get_if<MemberExpr>(&ast.exprs[calleeID.index].syntax);
            const bool bound = (member || callee.traitReceiver) && !callee.receiver.empty();
            const bool direct = target
                && !bound
                && !cCall
                && t.builtin.empty()
                && (std::holds_alternative<NameExpr>(ast.exprs[calleeID.index].syntax) || std::holds_alternative<PathExpr>(ast.exprs[calleeID.index].syntax));
            std::vector<Operand> args;
            std::vector<std::optional<Operand>> slots(callable && !cCall ? sig.parts.size() - 1
                : t.arguments ? t.arguments->size() : call.arguments.items.size());
            const auto region = nextRegion++;
            std::optional<Place> frameSource;
            if (bound) {
                const auto receiver = callee.traitReceiver ? *callee.traitReceiver : member->operand;
                auto p = expression(receiver);
                if (member && member->dereference) p = dereference(p, at);
                if (types.table[types.table.valueType(t.type)].form == TypeForm::Iterator && callee.receiver != "~self") frameSource = p;
                if (marker(receiver, "!"))
                    error(at, "own.receiver-marker", "A method receiver cannot be marked with `!`.", "Call the method directly on its receiver.");
                if (callee.receiver == "self!") emit({InstructionKind::Observe, p, at, "grant"});
                hold(p, region, callee.receiver == "~self" ? "consume" : callee.receiver == "self!" ? "borrow-mut" : "borrow", at);
                if (target && !slots.empty()) {
                    if (callee.receiver == "~self") p = value(p.type, "move", at, {{p, Access::Move}});
                    slots[0] = Operand{p, callee.receiver == "~self" ? Access::Move : Access::Read};
                }
                else args.push_back({p});
            }
            else if (!variant && !cCall && !direct && !qualifiedOperator) {
                auto p = expression(calleeID);
                if (!t.target && types.table[types.table.valueType(t.type)].form == TypeForm::Iterator
                    && (sig.form == TypeForm::Function || !sig.captures.empty())) frameSource = p;
                if (sig.captures.empty()) {
                    if (sig.form == TypeForm::Function) hold(p, region, "callee", at);
                    args.push_back({snapshot(p, at)});
                }
                else {
                    const bool writable = std::ranges::any_of(sig.captures, [&](auto capture) { return types.table[capture].form == TypeForm::Mutable; });
                    if (writable) emit({InstructionKind::Observe, p, at, "grant"});
                    hold(p, region, writable ? "callee-mut" : "callee", at);
                    args.push_back({p});
                }
            }
            std::vector<TypedArgument> sourceArguments;
            if (!t.arguments) {
                for (std::size_t i = 0; i < call.arguments.items.size(); ++i) {
                    const auto& arg = call.arguments.items[i];
                    if (arg.value) sourceArguments.push_back({*arg.value, arg.at.source,
                        i < t.argumentSlots.size() ? t.argumentSlots[i] : i, expansionPath});
                }
            }
            for (const auto& arg : t.arguments ? *t.arguments : sourceArguments) {
                InExpansion frame(expansionPath, arg.expansion);
                const auto slot = arg.slot;
                const auto argument = arg.value;
                const auto sourceSlot = slot < t.parameterSlots.size() ? t.parameterSlots[slot] : slot;
                const bool marked = marker(argument, "~");
                const bool consume = cCall || variant || (callable && slot < sig.transfers.size() && sig.transfers[slot]);
                const bool partialSlot = target
                    && target->contracts
                    && sourceSlot < target->parameters.items.size()
                    && target->parameters.items[sourceSlot].name
                    && std::ranges::any_of(target->contracts->items, [&](const auto& c) { return !c.path.empty() && c.path.front().symbol == target->parameters.items[sourceSlot].name->symbol; });
                const bool consumeMarker = marked && (consume || partialSlot);
                auto operand = argument;
                if (consumeMarker) {
                    while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[operand.index].syntax)) operand = group->expression;
                    operand = std::get<PrefixExpr>(ast.exprs[operand.index].syntax).operand;
                }
                auto p = iteratorArgument(operand, callable && !consume && !partialSlot);
                const bool acceptsMove = consume && (info(argument).category != ValueCategory::Place || implicitDup(p.type));
                const bool mutableView = callable && slot + 1 < sig.parts.size() && types.table[sig.parts[slot + 1]].form == TypeForm::Mutable && !consume;
                const bool place = info(operand).category == ValueCategory::Place || (!fn.locals[p.local].temporary && !consumeMarker);
                const bool granted = marker(operand, "!");
                if ((callable || variant) && !consume && place && granted != mutableView)
                    error(
                        arg.source,
                        "own.view-marker",
                        mutableView ? "This parameter takes a mutable view." : "This parameter takes an immutable view.",
                        mutableView ? "Grant mutable access to this argument with `!`." : "Remove `!`."
                    );
                if ((consume || partialSlot) && place && !marked && (mutableView || !implicitDup(p.type)))
                    error(arg.source, "own.missing-void-marker", "This argument consumes a named place.", "Mark it with `~`.");
                Operand input{p};
                if ((consume || partialSlot) && !marked && place) implicitCopy(argument, p);
                if (partialSlot) {
                    if (!marked && place && implicitDup(p.type)) p = snapshot(p, arg.source, true);
                    input = {p, Access::Address};
                    emit({InstructionKind::Observe, p, arg.source});
                    for (const auto& part : contract(target, sourceSlot, p)) {
                        hold(part, region, "consume", arg.source);
                        emit({InstructionKind::Observe, part, arg.source, "consume-part"});
                    }
                    // Any writes through the mutable view and moves of the contracted fields
                    // together cover the argument. Reserve it after consuming the fields.
                    hold(p, region, mutableView ? "borrow-mut" : "borrow", arg.source);
                } else if (consumeMarker) {
                    hold(p, region, "consume", arg.source);
                    p = value(p.type, "move", arg.source, {{p, Access::Move}});
                    input = {p, Access::Move};
                } else if (acceptsMove) {
                    p = snapshot(p, arg.source, true);
                    input = take(p);
                } else {
                    hold(p, region, mutableView ? "borrow-mut" : "borrow", arg.source);
                    // The callee may observe writes through another path, including through a global.
                    input = {p};
                }
                if (slot < slots.size()) slots[slot] = input;
                else { fn.complete = false; args.push_back(input); }
            }
            for (const auto& [slot, argument] : callee.traitDefaults)
                if (slot < slots.size() && !slots[slot])
                    slots[slot] = take(value(sig.parts[slot + 1], "comptime." + std::to_string(argument.index), at));
            for (std::size_t i = 0; i < slots.size(); ++i) {
                const auto sourceSlot = i < t.parameterSlots.size() ? t.parameterSlots[i] : i;
                const auto explicitDefault = t.runtimeDefaults.find(i);
                if (!slots[i] && target && explicitDefault != t.runtimeDefaults.end()) {
                    auto p = defaultValue(callee.traitDeclaration.value_or(*t.target), explicitDefault->second, sig.parts[i + 1], at, t.instance);
                    slots[i] = take(p);
                }
                if (!slots[i] && !callee.traitDeclaration && target && sourceSlot < target->parameters.items.size() && !target->parameters.items[sourceSlot].defaults.empty()) {
                    auto p = defaultValue(*t.target, target->parameters.items[sourceSlot].defaults.front(), sig.parts[i + 1], at, t.instance);
                    slots[i] = take(p);
                }
                if (slots[i]) args.push_back(*slots[i]);
            }
            hold(resultSlot, region, "release", at);
            if (variant) return value(t.type, "variant", at, std::move(args), t.target);
            if (!callable && sig.form != TypeForm::Iterator) fn.complete = false;
            auto result = temp(t.type, at);
            const bool never = types.table[t.type].name == "^";
            std::vector<BlockID> edges;
            if (!never) edges.push_back(block());
            const bool indirect = !cCall && t.builtin.empty() && !qualifiedOperator && !direct && !bound;
            end({
                ExitKind::Call,
                at,
                edges,
                std::move(args),
                cCall ?
                    (index.cImports.external(*t.target)->variadic ? "c-variadic" : "c-call")
                    : !t.builtin.empty() ?
                        std::string(t.builtin)
                        : qualifiedOperator ?
                            "operator"
                            : direct ?
                                "direct"
                                : bound ?
                                    "method"
                                    : "invoke",
                result,
                callee.type,
                t.dispatchSlot || indirect ? std::nullopt : t.target,
                indirect ? std::nullopt : t.instance
            });
            fn.blocks[current].exit->dispatchSlot = t.dispatchSlot;
            fn.blocks[current].exit->inlineFrame = inlineIterator == id && (direct || bound || qualifiedOperator) && !t.dispatchSlot;
            if (!never) {
                current = edges.front();
                if (frameSource) emit({InstructionKind::Observe, result, at, "frame-address", {{*frameSource}}});
            }
            return result;
        }
        inline void body(BodySyntax b, std::optional<Place> dst, std::size_t tempScope) {
            if (const auto* stmt = std::get_if<StmtID>(&b)) statement(*stmt);
            else {
                auto id = std::get<ExprID>(b);
                const auto at = ast.exprs[id.index].source;
                auto saved = std::exchange(expressionScope, expressionScope.value_or(tempScope));
                auto p = dst && types.table[dst->type].name != "void" ? consumed(id) : expression(id);
                expressionScope = saved;
                if (dst && types.table[dst->type].name != "void") assign(*dst, "copy", at, {take(p)});
                else emit({InstructionKind::Observe, p, at});
            }
        }
        inline void bindUnwrapped(const ConditionHead& head, Place tagged) {
            auto binding = declare(*head.name, scopes.size() - 1, true);
            const auto at = head.at.source;
            const auto payload = info(head.condition).unwrapBindingPayload.value_or(binding.type);
            if (payload.index <= TypeTable::inferred.index || binding.type.index <= TypeTable::inferred.index
                || !types.table.accepts(binding.type, payload, false)) {
                fn.complete = false;
                assign(binding, "unit", at);
                return;
            }
            if (types.table.valueType(binding.type) == payload) assign(binding, "success", at, {take(tagged)});
            else {
                auto item = value(payload, "success", at, {take(tagged)});
                assign(binding, "copy", at, {take(item)});
            }
        }

        template<typename ID>
        inline Place conditional(ID id, const ConditionHead& head, BodySyntax yesBody, std::optional<BodySyntax> noBody) {
            const auto at = head.at.source;
            SemanticTypeID type = primitive("void");
            if constexpr (std::is_same_v<ID, ExprID>) type = info(id).type;
            auto result = temp(type, at);
            if (types.table[type].name == "void") assign(result, "unit", at);
            if (const auto chosen = info(head.condition).compileTimeBranch) {
                const auto done = block();
                controls.push_back({{id}, done, {}, scopes.size(), result});
                scopes.emplace_back();
                if (*chosen) body(yesBody, result, scopes.size() - 2);
                else if (noBody) body(*noBody, result, scopes.size() - 2);
                pop(at);
                jump(done, at);
                controls.pop_back();
                current = done;
                return result;
            }
            const auto yes = block(), no = block(), done = block();
            auto test = head.name ? snapshot(expression(head.condition), ast.exprs[head.condition.index].source, true) : condition(head.condition);
            if (head.name) end({ExitKind::Switch, at, {yes, no}, {{test}}, "unwrap", {}, {}, {}, {}, {"success", "failure"}});
            else branch(test, yes, no, at);
            controls.push_back({{id}, done, {}, scopes.size(), result});
            current = yes;
            scopes.emplace_back();
            if (head.name) bindUnwrapped(head, test);
            body(yesBody, result, scopes.size() - 2);
            pop(at);
            jump(done, at);
            current = no;
            scopes.emplace_back();
            if (noBody) body(*noBody, result, scopes.size() - 2);
            pop(at);
            jump(done, at);
            controls.pop_back();
            current = done;
            return result;
        }
        inline std::string patternLabel(PatternID id, const TypedPattern* pattern) const {
            if (pattern && pattern->variant) {
                const auto ref = *pattern->variant;
                return "variant." + std::to_string(ref.file) + "." + std::to_string(ref.declaration.index) + "." + std::to_string(ref.declarator);
            }
            const auto* p = std::get_if<OperandPattern>(&ast.patterns[id.index].syntax);
            if (!p) return "?";
            const auto bits = [&](ExprID e) { const auto n = info(e).constantBits; return n ? std::to_string(*n) : "?"; };
            if (const auto* r = std::get_if<RangeExpr>(&ast.exprs[p->expression.index].syntax))
                return (r->first ? bits(*r->first) : "") + (r->inclusive ? "..=" : "..") + (r->last ? bits(*r->last) : "");
            return bits(p->expression);
        }
        inline Place match(ExprID id, Place subject, const MatchBody& m, bool owned, bool grants = false) {
            const auto& t = info(id);
            auto result = temp(t.type, m.at.source);
            if (types.table[t.type].name == "void") assign(result, "unit", m.at.source);
            const auto entry = current, done = block();
            Exit sw{ExitKind::Switch, m.at.source, {}, {{subject}}, "match"};
            controls.push_back({{id}, done, {}, scopes.size(), result});
            for (const auto& arm : m.arms) {
                const auto armBlock = block();
                if (arm.otherwise) { sw.edges.push_back(armBlock); sw.labels.emplace_back(); }
                current = armBlock;
                scopes.emplace_back();
                std::optional<Place> payload;
                for (auto patternID : arm.patterns) {
                    const auto found = std::ranges::find(t.patterns, patternID, &TypedPattern::pattern);
                    const auto* pattern = found == t.patterns.end() ? nullptr : &*found;
                    sw.edges.push_back(armBlock);
                    sw.labels.push_back(patternLabel(patternID, pattern));
                    if (pattern && pattern->binding) {
                        auto b = binding(*pattern->binding);
                        if (!b) continue;
                        if (!payload) {
                            auto src = project(subject, {ProjectionKind::Payload, pattern->payload});
                            payload = local(b->type, std::string(names.text(b->name)), b->site, owned, false, scopes.size() - 1);
                            fn.locals[payload->local].writable = grants && !owned;
                            assign(*payload, "payload-binding", b->site, {Operand{src, owned ? Access::Move : Access::Read}});
                        }
                        locals[b->site.begin] = payload->local;
                    }
                }
                body(arm.body, result, scopes.size() - 2);
                pop(arm.at.source);
                jump(done, arm.at.source);
            }
            controls.pop_back();
            current = entry;
            if (sw.edges.empty()) end({ExitKind::Unreachable, m.at.source});
            else end(std::move(sw));
            current = done;
            return result;
        }
        inline Place returnValue(ExprID id) {
            return types.table[fn.bodyResult()].name == "void" ? expression(id) : consumed(id);
        }
        inline void finishReturn(std::optional<Place> p, SourceRange at) {
            // An illegal ordinary return in a ^ body has already been diagnosed.
            // Never manufacture an assignment to a result slot with no values.
            if (types.table[fn.bodyResult()].name == "^") {
                if (open()) end({ExitKind::Unreachable, at});
                return;
            }
            if (p && types.table[fn.bodyResult()].name != "void") assign(resultSlot, "copy", at, {take(*p)});
            cleanup(0, at);
            Exit exit{ExitKind::Return, at};
            if (p && types.table[fn.bodyResult()].name != "void") exit.inputs.push_back({resultSlot, Access::Move});
            end(std::move(exit));
        }
        inline void leave(std::optional<ControlTarget> target, bool continuing, std::optional<Place> value, SourceRange at) {
            for (const auto& c : std::views::reverse(controls)) if (target && c.target.node == target->node) {
                if (c.result && value) assign(*c.result, "copy", at, {take(*value)});
                cleanup(c.depth, at);
                jump(continuing ? c.step.value_or(c.done) : c.done, at);
                return;
            }
            fn.complete = false;
            end({ExitKind::Unreachable, at});
        }
        inline Place unwrap(ExprID id, const UnwrapExpr& u) {
            const auto at = ast.exprs[id.index].source;
            const auto& t = info(id);
            auto result = temp(t.type, at);
            auto operand = expression(u.operand);
            const auto enclosing = expressionScope.value_or(scopes.size() - 1);
            scopes.emplace_back();
            auto saved = std::exchange(expressionScope, scopes.size() - 1);
            auto src = snapshot(operand, ast.exprs[u.operand.index].source, true);
            expressionScope = enclosing;
            const auto success = block(), failed = block(), done = block();
            end({ExitKind::Switch, at, {success, failed}, {{src}}, "unwrap", {}, {}, {}, {}, {"success", "failure"}});
            current = success;
            const bool hasPayload = types.table[t.type].name != "void";
            assign(result, hasPayload ? "success" : "unit", at, {take(src)});
            jump(done, at);
            current = failed;
            if (u.handler.block) {
                controls.push_back({{id}, done, {}, scopes.size(), result});
                statement(*u.handler.block);
                controls.pop_back();
                if (!hasPayload) assign(result, "unit", at);
            }
            else if (u.handler.match) assign(result, "copy", at, {take(match(id, src, *u.handler.match, true))});
            else if (u.handler.action) {
                const auto op = names.text(*u.handler.action);
                std::optional<Place> v;
                if (u.handler.value) v = expression(*u.handler.value);
                if (op == "return") {
                    if (!v && types.table[fn.bodyResult()].name != "void") v = value(fn.bodyResult(), "propagate-failure", at, {take(src)});
                    finishReturn(v, at);
                } else if (op == "break" || op == "continue") leave(t.exit, op == "continue", v, at);
            }
            else if (u.handler.value) assign(result, "copy", at, {take(consumed(*u.handler.value))});
            jump(done, at);
            current = done;
            pop(at);
            expressionScope = saved;
            return result;
        }
        inline const TypedStatement* statementInfo(StmtID id) const {
            if (const auto* expanded = currentExpansion()) {
                const auto it = expanded->statements.find(id.index);
                if (it != expanded->statements.end()) return &it->second;
            }
            const auto& map = instance ? instance->statements : types.files.at(ast.file).statements;
            auto it = map.find(id.index);
            return it == map.end() ? nullptr : &it->second;
        }
        inline void variables(DeclID id, std::size_t scope) {
            if (const auto* vars = std::get_if<VariableDecl>(&ast.decls[id.index].syntax))
                for (const auto& item : vars->declarators) {
                    if (!item.name || item.comptimeParameters) continue;
                    auto p = declare(*item.name, scope, true);
                    auto v = expression(item.initializer);
                    const bool transfer = item.operation && names.text(*item.operation) == ":=";
                    if (!transfer) implicitCopy(item.initializer, v);
                    if (transfer && !indirect(v)) error(item.at.source, "own.transfer-place", "A transfer initializer needs an indirect source.", "Use `=` here.");
                    assign(p, "copy", item.at.source, {transfer && indirect(v) ? Operand{v, Access::Transfer} : take(v)});
                }
        }
        inline void destructure(const DestructuringStmt& d, std::size_t scope) {
            auto src = expression(d.initializer);
            const auto& shape = types.table[types.table.valueType(src.type)];
            const auto m = shape.declaration ? index.members.find(*shape.declaration) : index.members.end();
            for (std::size_t i = 0; i < d.bindings.size(); ++i) {
                const auto [name, field] = d.names(d.bindings[i]);
                if (!name) continue;
                auto p = declare(*name, scope, true);
                Projection part{ProjectionKind::Field, p.type, field ? std::string(names.text(field->symbol)) : ""};
                if (d.positional && m != index.members.end() && i < m->second.fields.size()) {
                    auto ref = m->second.fields[i];
                    const auto& f = std::get<FieldDecl>(index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax).fields[ref.declarator];
                    if (f.name) part.member = names.text(f.name->symbol);
                } else if (d.positional) part = {ProjectionKind::Element, p.type, {}, {}, i};
                assign(p, "copy", name->at.source, {take(project(src, part))});
            }
        }
        inline void packLoop(StmtID id, const ForStmt& loop, const IteratorFor& head, const TypedStatement& checked) {
            const auto at = ast.stmts[id.index].source;
            auto iterable = head.iterable;
            if (const auto* marker = std::get_if<PostfixExpr>(&ast.exprs[iterable.index].syntax)) iterable = marker->operand;
            const auto done = block();
            for (std::size_t i = 0; i < *checked.packIterations; ++i) {
                const auto next = block();
                auto path = expansionPath;
                path.emplace_back(at.begin, i);
                InExpansion frame(expansionPath, std::move(path));
                controls.push_back({{id}, done, next, scopes.size(), {}});
                scopes.emplace_back();
                if (checked.runtimePack && head.name) {
                    if (const auto element = bound(iterable, i)) {
                        auto p = declare(*head.name, scopes.size() - 1, false);
                        fn.locals[p.local].iterationView = true;
                        fn.locals[p.local].packElementView = element->local;
                        assign(p, "iteration-binding", head.at.source, {{*element}});
                    }
                    else fn.complete = false;
                }
                statement(loop.body);
                pop(at);
                controls.pop_back();
                jump(next, at);
                current = next;
            }
            jump(done, at);
            current = done;
        }

        inline void loop(StmtID id, const ForStmt& f) {
            const auto at = ast.stmts[id.index].source;
            if (const auto* checked = statementInfo(id); checked && checked->packIterations) {
                if (f.head) if (const auto* head = std::get_if<IteratorFor>(&*f.head)) packLoop(id, f, *head, *checked);
                return;
            }
            scopes.emplace_back();
            const auto* c = f.head ? std::get_if<CStyleFor>(&*f.head) : nullptr;
            const auto* it = f.head ? std::get_if<IteratorFor>(&*f.head) : nullptr;
            const auto* r = f.head ? std::get_if<RangeFor>(&*f.head) : nullptr;
            const auto* conditionHead = f.head ? std::get_if<ConditionHead>(&*f.head) : nullptr;
            const auto conditionExpr = c ? std::optional{c->condition}
                : conditionHead ? std::optional{conditionHead->condition} : std::nullopt;
            const auto* unwrap = conditionHead && conditionHead->name ? conditionHead : nullptr;
            std::optional<Place> iterator;
            if (c && c->initializer) {
                scopes.emplace_back();
                if (const auto* d = std::get_if<DeclID>(&*c->initializer)) variables(*d, scopes.size() - 2);
                else expression(std::get<ExprID>(*c->initializer));
                pop(at);
            }
            if (it || r) {
                const auto iterable = it ? it->iterable : r->range;
                if (marker(iterable, "~")) error(at, "own.loop-void", "A loop cannot consume its iterable.");
                const auto* s = statementInfo(id);
                if (s && s->iterator == TypeTable::error) {
                    fn.complete = false;
                    pop(at);
                    end({ExitKind::Unreachable, at});
                    return;
                }
                auto src = iteratorArgument(iterable, true);
                if (!open()) { pop(at); return; }
                const auto iteratorType = s && s->iterator ? *s->iterator : src.type;
                if (types.table[iteratorType].form != TypeForm::Iterator) {
                    fn.complete = false;
                    pop(at);
                    end({ExitKind::Unreachable, at});
                    return;
                }
                const auto target = info(iterable).iterationOperator;
                const bool direct = types.table[types.table.valueType(src.type)].form == TypeForm::Iterator;
                if (direct) emit({InstructionKind::Observe, src, at, "resume"});
                iterator = direct ? src : target ? operatorCall(*target, iteratorType, at, {{src}}, info(iterable).iterationInstance, true)
                    : builtinIterator(iteratorType, src, at, true);
                if (!fn.locals[src.local].temporary || fn.locals[src.local].global || indirect(src)) {
                    auto region = value(primitive("void"), "unit", at);
                    Instruction loan{InstructionKind::Observe, src, at, marker(iterable, "!") || direct ? "loop-mut" : "loop"};
                    loan.region = region.local;
                    emit(std::move(loan));
                }
            }
            const auto head = block(), bodyBlock = block(), step = block(), done = block();
            jump(head, at);
            current = head;
            std::optional<Place> nextItem;
            std::optional<Place> unwrapped;
            const auto loopDepth = scopes.size();
            if (conditionExpr) {
                const auto expr = *conditionExpr;
                scopes.emplace_back();
                const auto no = block();
                if (unwrap) {
                    const auto exprAt = ast.exprs[expr.index].source;
                    unwrapped = snapshot(consumed(expr), exprAt, true);
                    end({ExitKind::Switch, at, {bodyBlock, no}, {{*unwrapped}}, "unwrap", {}, {}, {}, {}, {"success", "failure"}});
                    current = no;
                    cleanup(loopDepth, at);
                    jump(done, at);
                } else {
                    auto p = condition(expr);
                    const auto yes = block();
                    branch(p, yes, no, at, info(expr).constantBits);
                    current = yes; cleanup(loopDepth, at); jump(bodyBlock, at);
                    current = no; pop(at); jump(done, at);
                }
            } else if (iterator) {
                scopes.emplace_back();
                const auto& parts = types.table[types.table.valueType(iterator->type)].parts;
                const auto yielded = parts.front(), returned = parts.back();
                if (types.table[yielded].name != "void" || (it && it->name)) nextItem = temp(yielded, at);
                Exit next{ExitKind::Switch, at, {bodyBlock, done}, {{*iterator, Access::Address}}, "iterator-next", nextItem, {}, {}, {}, {"yield", "finished"}};
                if (types.table[returned].name != "void" && types.table[returned].name != "^") {
                    const auto discard = block();
                    next.iteratorReturn = local(returned, {}, at, true, true, scopes.size());
                    next.edges.push_back(discard);
                    next.labels.push_back("return");
                    const auto resume = current;
                    current = discard;
                    emit({InstructionKind::Destroy, *next.iteratorReturn, at, "remaining"});
                    emit({InstructionKind::Dead, *next.iteratorReturn, at});
                    jump(done, at);
                    current = resume;
                }
                end(std::move(next));
            } else jump(bodyBlock, at);
            controls.push_back({{id}, done, step, loopDepth, {}});
            current = bodyBlock;
            if (unwrap) bindUnwrapped(*unwrap, *unwrapped);
            else if (!iterator) scopes.emplace_back();
            if (it && it->name && nextItem) {
                const auto* checked = statementInfo(id);
                const bool view = checked && checked->iterationView;
                auto p = declare(*it->name, scopes.size() - 1, !view);
                fn.locals[p.local].iterationView = view;
                if (view && types.table[nextItem->type].form == TypeForm::Pointer)
                    assign(p, "iteration-binding", it->at.source, {{dereference(*nextItem, at)}});
                else if (p.type != TypeTable::error) {
                    const auto converted = checked ? convert(*nextItem, at, checked->itemConversions) : *nextItem;
                    assign(p, "copy", it->at.source, {take(converted)});
                }
            }
            statement(f.body);
            pop(at);
            jump(step, at);
            current = step;
            if (c && c->step) {
                scopes.emplace_back();
                expression(*c->step);
                pop(at);
            }
            jump(head, at);
            controls.pop_back();
            current = done;
            pop(at);
        }
        inline void statement(StmtID id) {
            auto saved = std::exchange(expressionScope, std::nullopt);
            lowerStatement(id);
            expressionScope = saved;
        }
        inline std::span<const StmtID> lowerSequence(std::span<const StmtID> items, SourceRange& exit) {
            while (!items.empty()) {
                const auto id = items.front();
                items = items.subspan(1);
                statement(id);
                // A join block can be open even though all branches have exited.
                const auto* info = statementInfo(id);
                if (!open() || (info && types.table[info->type].name == "^")) {
                    exit = ast.stmts[id.index].source;
                    break;
                }
            }
            return items;
        }

        inline void checkUnreachable(std::span<const StmtID> items, SourceRange exit) {
            // Lower each disconnected sequence in isolation. Its locals and edges
            // must never become part of the executable function, even for a break
            // or continue targeting an enclosing loop.
            Lowerer tail(index, names, types, resolved, fn.source, fn.instance, {checkedArithmetic, recordImplicitCopies}, program);
            tail.fn.locals = fn.locals;
            tail.fn.result = fn.result;
            tail.fn.generatorReturn = fn.generatorReturn;
            tail.fn.destructorSelf = fn.destructorSelf;
            tail.resultSlot = resultSlot;
            tail.locals = locals;
            tail.scopes = scopes;
            tail.incoming = InitializationAnalysis(fn, program, types.table).afterExit(current, exit, incoming);
            while (!items.empty()) {
                const auto at = ast.stmts[items.front().index].source;
                items = tail.lowerSequence(items, exit);
                tail.end({ExitKind::Unreachable, at});
                AccessAnalysis(tail.fn, program, types.table).run();
                InitializationAnalysis(tail.fn, program, types.table).run(&tail.incoming);
                if (items.empty()) break;
                tail.incoming = InitializationAnalysis(tail.fn, program, types.table).afterExit(tail.current, exit, std::move(tail.incoming));
                tail.fn.blocks.assign(1, {});
                tail.current = 0;
            }
        }

        inline void lowerStatement(StmtID id) {
            if (!open()) return;
            const auto& node = ast.stmts[id.index];
            const auto at = node.source;
            if (const auto* b = std::get_if<BlockStmt>(&node.syntax)) {
                scopes.emplace_back();
                SourceRange exit{};
                auto remaining = lowerSequence(b->statements, exit);
                if (!remaining.empty() && !definition) checkUnreachable(remaining, exit);
                if (b->hole) { fn.complete = false; end({ExitKind::Unreachable, at}); }
                pop(at);
                return;
            }
            const auto scope = scopes.size() - 1;
            scopes.emplace_back();
            const auto& s = node.syntax;
            if (const auto* r = std::get_if<ReturnStmt>(&s)) finishReturn(r->value ? std::optional{returnValue(*r->value)} : std::nullopt, at);
            else if (const auto* b = std::get_if<ExpressionBodyStmt>(&s)) finishReturn(returnValue(b->expression), at);
            else if (const auto* e = std::get_if<ExpressionStmt>(&s)) {
                auto p = expression(e->expression);
                emit({InstructionKind::Observe, p, at});
            }
            else if (const auto* d = std::get_if<DeclarationStmt>(&s)) variables(d->declaration, scope);
            else if (const auto* unpack = std::get_if<DestructuringStmt>(&s)) destructure(*unpack, scope);
            else if (const auto* f = std::get_if<ForStmt>(&s)) loop(id, *f);
            else if (const auto* i = std::get_if<IfStmt>(&s))
                conditional(id, i->head, i->thenBranch, i->otherwise ? std::optional<BodySyntax>(*i->otherwise) : std::nullopt);
            else if (std::holds_alternative<BreakStmt>(s) || std::holds_alternative<ContinueStmt>(s)) {
                std::optional<Place> p;
                if (const auto* brk = std::get_if<BreakStmt>(&s); brk && brk->value) p = consumed(*brk->value);
                const auto* stmt = statementInfo(id);
                leave(stmt ? stmt->target : std::nullopt, std::holds_alternative<ContinueStmt>(s), p, at);
            } else if (const auto* y = std::get_if<YieldStmt>(&s)) {
                if (!fn.generatorReturn) {
                    if (y->value) expression(*y->value);
                    pop(at);
                    return;
                }
                const auto yielded = types.table[fn.result].parts.front();
                std::vector<Operand> args;
                if (y->value) {
                    auto p = types.table[yielded].name == "void" ? expression(*y->value) : consumed(*y->value);
                    if (types.table[yielded].name != "void" && open()) {
                        auto output = local(yielded, "$yield", at, true, true, scopes.size());
                        assign(output, "capture-value", at, {take(p)});
                        args.push_back({output, Access::Move});
                    }
                }
                pop(at);
                if (!open()) return;
                const auto next = block(), destroyed = block();
                suspend({ExitKind::Yield, at, {next, destroyed}, std::move(args)});
                current = destroyed;
                cleanup(0, at);
                end({ExitKind::Return, at, {}, {}, "generator-drop"});
                current = next;
                return;
            } else fn.complete = false;
            pop(at);
        }
    public:
        inline Lowerer(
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

        inline Function initializer(ExprID id) {
            const auto at = ast.exprs[id.index].source;
            fn.name = "default." + std::to_string(id.index);
            fn.result = info(id).type;
            fn.initializer = id;
            resultSlot = local(fn.result, "$return", at, true, true, scopes.size());
            finishReturn(returnValue(id), at);
            return std::move(fn);
        }
        inline Function forward(const std::vector<std::optional<TraitTarget>>& targets, SourceRange at) {
            fn.signature = instance->signature;
            const auto& sig = types.table[fn.signature];
            fn.result = sig.parts.front();
            const auto& syntax = ast.decls[fn.source.declaration.index].syntax;
            std::size_t receiver = 0;
            if (const auto* method = std::get_if<FunctionDecl>(&syntax)) fn.name = names.text(method->name->symbol);
            else {
                const auto& op = std::get<OperatorDecl>(syntax);
                fn.name = "op" + (op.operation.spelling ? std::string(names.text(*op.operation.spelling)) : " as");
                if (!op.parameters.items.empty() && !op.parameters.items.front().receiver) receiver = 1;
            }
            resultSlot = local(fn.result, "$return", at, true, true, scopes.size());
            std::vector<Operand> args;
            for (std::size_t i = 0; i < sig.transfers.size(); ++i) {
                auto p = local(sig.parts[i + 1], "$arg" + std::to_string(i), at, sig.transfers[i], false, 0);
                fn.locals[p.local].parameter = true;
                assign(p, "parameter", at);
                args.push_back({p, sig.transfers[i] ? Access::Move : Access::Read});
            }
            const auto& variants = records.at(*instance->owner).variants;
            if (receiver >= args.size() || targets.size() != variants.size()) {
                fn.complete = false;
                end({ExitKind::Unreachable, at});
                return std::move(fn);
            }
            Exit sw{ExitKind::Switch, at, {}, {{args[receiver].place}}, "match"};
            for (std::size_t i = 0; i < targets.size(); ++i) {
                const auto& v = variants[i];
                const auto ref = v.declaration;
                sw.labels.push_back("variant." + std::to_string(ref.file) + "." + std::to_string(ref.declaration.index) + "." + std::to_string(ref.declarator));
                current = block();
                sw.edges.push_back(current);
                if (!targets[i]) {
                    if (v.payload != TypeTable::deferred || types.table[fn.result].name != "void") fn.complete = false;
                    finishReturn({}, at);
                    continue;
                }
                const auto& target = *targets[i];
                auto inputs = args;
                const auto signature = types.instances[target.instance].signature;
                if (types.table[signature].parts.size() <= receiver + 1) {
                    fn.complete = false;
                    end({ExitKind::Unreachable, at});
                    continue;
                }
                inputs[receiver].place = project(inputs[receiver].place, {ProjectionKind::Payload, types.table[signature].parts[receiver + 1]});
                const auto next = block();
                end({ExitKind::Call, at, {next}, std::move(inputs), "method", resultSlot, signature, target.declaration, target.instance});
                current = next;
                cleanup(0, at);
                Exit exit{ExitKind::Return, at};
                if (types.table[fn.result].name != "void") exit.inputs.push_back({resultSlot, Access::Move});
                end(std::move(exit));
            }
            fn.blocks[0].exit = std::move(sw);
            return std::move(fn);
        }

        inline std::optional<Function> run(std::optional<ExprID> lambda = {}) {
            const auto& node = ast.decls[fn.source.declaration.index];
            if (!lambda && fn.instance && types.forwarding.contains(*fn.instance))
                return forward(types.forwarding.at(*fn.instance), node.source);
            const auto* function = std::get_if<FunctionDecl>(&node.syntax);
            const auto* destructor = std::get_if<DestructorDecl>(&node.syntax);
            const auto* op = std::get_if<OperatorDecl>(&node.syntax);
            const Parameters* params = nullptr;
            BodySyntax b;
            SemanticTypeID signature{};
            if (lambda) {
                const auto& expr = std::get<LambdaExpr>(ast.exprs[lambda->index].syntax);
                signature = info(*lambda).type;
                if (types.table[signature].form != TypeForm::Closure) return {};
                b = expr.body;
                params = &expr.parameters;
                fn.name = "lambda." + std::to_string(lambda->index);
                fn.lambda = lambda;
            } else if (function && function->body && function->name && statementInfo(*function->body)) {
                const auto* n = binding(function->name->at.source);
                signature = instance ? instance->signature : n ? n->type : TypeTable::deferred;
                b = *function->body;
                params = &function->parameters;
                fn.name = names.text(function->name->symbol);
                auto exported = types.cExports.find(function->name->symbol);
                fn.cExport = exported != types.cExports.end() && exported->second == fn.source;
                if (!ast.module && fn.name == "main") {
                    const auto& scope = index.graph.files.at(ast.file).names;
                    auto named = scope.find(function->name->symbol);
                    fn.entry = named != scope.end() && named->second == ModuleBinding{fn.source};
                }
            } else if (destructor && statementInfo(destructor->body)) {
                b = destructor->body;
                fn.name = "~self";
                fn.result = primitive("void");
            } else if (op && op->body && statementInfo(*op->body)) {
                b = *op->body;
                signature = instance ? instance->signature : types.operatorSignatures.at({ast.file, fn.source.declaration.index});
                params = &op->parameters;
                if (op->operation.spelling) {
                    const auto spelling = names.text(*op->operation.spelling);
                    fn.name = (spelling == "if" || spelling.starts_with("in") ? "op " : "op") + std::string(spelling);
                }
                else fn.name = "op " + types.table.spelling(types.table[signature].parts.front());
            } else return {};
            fn.signature = signature;
            if (params && !types.table[signature].parts.empty()) fn.result = types.table[signature].parts.front();
            fn.complete = fn.result.index > TypeTable::inferred.index;
            if (types.table[fn.result].form == TypeForm::Iterator)
                if (const auto* stmt = std::get_if<StmtID>(&b); stmt && hasSourceYield(ast, *stmt))
                    fn.generatorReturn = types.table[fn.result].parts.back();
            if (!fn.generatorReturn) resultSlot = local(fn.result, "$return", node.source, true, true, scopes.size());
            if (lambda) for (const auto& c : std::get<LambdaExpr>(ast.exprs[lambda->index].syntax).captures.items) if (c.name) {
                auto p = declare(*c.name, 0, false);
                assign(p, "capture", c.at.source);
            }
            if (params) for (const auto& p : params->items) if (p.name) {
                if (p.pack && instance) {
                    const auto* pack = binding(p.name->at.source);
                    if (!pack || types.table[pack->type].form != TypeForm::Pack) { fn.complete = false; continue; }
                    const auto& elements = types.table[pack->type].parts;
                    for (std::size_t i = 0; i < elements.size(); ++i) {
                        auto parameter = local(elements[i], std::string(names.text(p.name->symbol)) + "[" + std::to_string(i) + "]",
                            p.name->at.source, p.transfer, false, 0);
                        packLocals.emplace(std::pair{p.name->at.source.begin, i}, parameter.local);
                        fn.locals[parameter.local].parameter = true;
                        assign(parameter, "parameter", p.at.source);
                    }
                    continue;
                }
                auto parameter = declare(*p.name, 0, p.transfer);
                fn.locals[parameter.local].parameter = true;
                if (!lambda) fn.locals[parameter.local].contract = contract(function, &p - params->items.data(), parameter, true);
                assign(parameter, "parameter", p.at.source);
            }
            if (!lambda && destructor && destructor->receiver) {
                auto receiver = declare(*destructor->receiver, 0, true);
                fn.destructorSelf = receiver.local;
                assign(receiver, "parameter", destructor->receiver->at.source);
            }
            if (fn.generatorReturn) {
                const auto next = block(), destroyed = block();
                suspend({ExitKind::GeneratorStart, node.source, {next, destroyed}});
                current = destroyed;
                cleanup(0, node.source);
                end({ExitKind::Return, node.source, {}, {}, "generator-drop"});
                current = next;
                resultSlot = local(fn.bodyResult(), "$return", node.source, true, true, scopes.size());
            }
            if (const auto* s = std::get_if<StmtID>(&b)) statement(*s);
            else finishReturn(returnValue(std::get<ExprID>(b)), ast.exprs[std::get<ExprID>(b).index].source);
            if (open()) {
                if (types.table[fn.bodyResult()].name == "void") finishReturn({}, node.source);
                else end({ExitKind::Unreachable, node.source});
            }
            return std::move(fn);
        }
    };

    inline Program lower(
        const NameIndex& index,
        const std::map<FileID, FileNames>& resolved,
        const Interner& names,
        const ProgramTypes& types,
        Options options = {},
        std::span<const std::size_t> definitions = {}
    ) {
        Program program;
        program.cClosures = types.cClosures;
        program.dispatchTables = types.dispatchTables;
        program.globalInitializers = types.globalConstants;
        for (std::size_t i = 0; i < types.table.entries.size(); ++i) {
            const SemanticTypeID type{i};
            const auto& shape = types.table[types.table.valueType(type)];
            if (shape.form == TypeForm::Array && shape.length) program.aggregateSizes[type] = *shape.length;
            else if (shape.declaration) {
                auto m = index.members.find(*shape.declaration);
                if (m == index.members.end() || (!m->second.complete && shape.parts.empty())) continue;
                if (!m->second.enumeration) program.aggregateSizes[type] = m->second.fields.size();
                if (type != types.table.valueType(type) || shape.form != TypeForm::Nominal) continue;
                auto& record = program.records[type];
                if (!m->second.destructors.empty()) {
                    record.destructor = m->second.destructors.front();
                    if (auto it = types.destructorInstances.find(type); it != types.destructorInstances.end()) record.destructorInstance = it->second;
                }
                for (auto ref : m->second.fields) {
                    const auto& f = std::get<FieldDecl>(index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax).fields[ref.declarator];
                    if (!f.name) continue;
                    const auto& decls = types.files.at(ref.file).declarations;
                    auto b = std::ranges::find_if(decls, [&](const auto& d) { return d.site.begin == f.name->at.source.begin; });
                    auto concrete = types.fieldTypes.find({type, ref.file, ref.declaration.index, ref.declarator});
                    record.fields.push_back({std::string(names.text(f.name->symbol)), concrete != types.fieldTypes.end() ? concrete->second : b == decls.end() ? TypeTable::deferred : b->type});
                }
                auto e = types.enums.find(type);
                if (e == types.enums.end()) continue;
                record.tag = e->second.tag;
                for (auto ref : m->second.blocks) {
                    const auto* decl = std::get_if<EnumDecl>(&index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax);
                    if (!decl) continue;
                    bool failure = false;
                    for (std::size_t slot = 0; slot < decl->body.variants.size(); ++slot) {
                        auto v = std::get_if<Variant>(&decl->body.variants[slot]);
                        if (!v) { failure = true; continue; }
                        if (!v->name) continue;
                        ref.declarator = slot;
                        auto d = std::ranges::find_if(e->second.discriminants, [&](const auto& pair) { return pair.first == ref; });
                        const auto& payloads = e->second.payloadTypes;
                        auto p = v->payload ? payloads.find({ref.file, v->payload->index}) : payloads.end();
                        record.variants.push_back({
                            ref,
                            std::string(names.text(v->name->symbol)),
                            p == payloads.end() ? TypeTable::deferred : p->second,
                            d == e->second.discriminants.end() ? 0 : d->second,
                            failure
                        });
                    }
                }
            }
        }
        std::set<std::pair<FileID, std::size_t>> lambdas;
        const auto add = [&](DeclarationRef ref, std::optional<std::size_t> instance) {
            const auto& ast = index.files.at(ref.file)->ast;
            if (index.cImports.external(ref)) return;
            const auto make = [&] { return Lowerer(index, names, types, resolved.at(ref.file), ref, instance, options, program, !definitions.empty()); };
            if (auto fn = make().run()) {
                program.functions.push_back(std::move(*fn));
                const auto at = ast.decls[ref.declaration.index].source;
                for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                    const auto& n = ast.exprs[i];
                    if (n.source.begin >= at.begin && n.source.end <= at.end && std::holds_alternative<LambdaExpr>(n.syntax))
                        if (auto child = make().run(ExprID{i})) {
                            if (!instance && !lambdas.emplace(ref.file, i).second) continue;
                            program.functions.push_back(std::move(*child));
                        }
                }
            }
        };
        if (!definitions.empty()) {
            for (const auto i : definitions) {
                const auto& body = types.instances[i];
                add({body.source.file, body.declaration}, i);
            }
            program.functions.clear();
            return program;
        }
        for (auto [file, tree] : index.files)
            for (std::size_t i = 0; i < tree->ast.decls.size(); ++i) add({file, DeclID{i}}, {});
        for (const auto& [file, tree] : index.files) {
            const auto& ast = tree->ast;
            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                const auto& expr = ast.exprs[i];
                if (
                    !std::holds_alternative<LambdaExpr>(expr.syntax)
                    || lambdas.contains({file, i})
                    || types.table[types.files.at(file).expressions[i].type].form != TypeForm::Closure
                ) continue;
                auto owner = std::ranges::find_if(
                    ast.decls,
                    [&](const auto& decl) {
                        return decl.source.begin <= expr.source.begin && expr.source.end <= decl.source.end;
                    }
                );
                if (owner == ast.decls.end()) continue;
                DeclarationRef ref{file, DeclID{static_cast<std::size_t>(owner - ast.decls.begin())}};
                if (auto fn = Lowerer(index, names, types, resolved.at(file), ref, {}, options, program).run(ExprID{i}))
                    program.functions.push_back(std::move(*fn));
            }
        }
        for (std::size_t i = 0; i < types.instances.size(); ++i) {
            const auto& instance = types.instances[i];
            const auto firstDiagnostic = program.diagnostics.size();
            const DeclarationRef ref{instance.source.file, instance.declaration};
            const auto& ast = index.files.at(ref.file)->ast;
            const auto& declaration = ast.decls[ref.declaration.index].syntax;
            if (std::holds_alternative<VariableDecl>(declaration) || std::holds_alternative<FieldDecl>(declaration)) {
                for (const auto& [expr, checked] : instance.expressions)
                    if (std::holds_alternative<LambdaExpr>(ast.exprs[expr].syntax))
                        if (auto lambda = Lowerer(index, names, types, resolved.at(ref.file), ref, i, options, program).run(ExprID{expr}))
                            program.functions.push_back(std::move(*lambda));
            } else add(ref, i);
            instance.annotate(program.diagnostics, firstDiagnostic, ast, types.table, names);
        }
        // The same checked default can appear at many call sites, including across module boundaries.
        std::set<std::pair<FileID, std::size_t>> constants;
        for (std::size_t i = 0; i < program.functions.size(); ++i) {
            std::vector<std::pair<DeclarationRef, ExprID>> needed;
            for (const auto& b : program.functions[i].blocks)
                for (const auto& op : b.instructions) if (op.constant && op.target && constants.emplace(op.constant->first, op.constant->second.index).second)
                    needed.emplace_back(*op.target, op.constant->second);
            for (auto [ref, id] : needed)
                program.functions.push_back(Lowerer(index, names, types, resolved.at(ref.file), ref, {}, options, program).initializer(id));
        }
        return program;
    }
} // namespace AOO::MIR