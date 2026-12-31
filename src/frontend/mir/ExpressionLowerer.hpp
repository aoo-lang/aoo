#pragma once

#include <set>

#include "MIRBuilder.hpp"
#include "analysis.hpp"

namespace AOO::Frontend::MIR {
    template<typename Derived>
    struct ExpressionLowerer : MIRBuilder {
        using MIRBuilder::MIRBuilder;

    protected:
        InitializationAnalysis::State incoming;

        struct Control {
            ControlTarget target;
            BlockID done;
            std::optional<BlockID> step;
            std::size_t depth;
            std::optional<Place> result;
        };
        std::vector<Control> controls;
        Place resultSlot{};
        std::optional<ExprID> inlineIterator{};

        struct ExpressionExit {};

        // Evaluate one CFG path. A non-returning subexpression abandons the
        // remainder of that path, while sibling arms still need lowering.
        template<typename Action>
        inline bool onPath(Action action) {
            const auto depth = scopes.size(), targets = controls.size(), firstBlock = fn.blocks.size();
            const auto temporaryScope = expressionScope;
            const auto iterator = inlineIterator;
            const auto arithmetic = checkedArithmetic;
            try {
                action();
                return true;
            } catch (const ExpressionExit&) {
                scopes.resize(depth);
                controls.resize(targets);
                expressionScope = temporaryScope;
                inlineIterator = iterator;
                checkedArithmetic = arithmetic;
                for (auto& block : fn.blocks | std::views::drop(firstBlock))
                    if (!block.exit) block.exit = Exit{ExitKind::Unreachable, fn.blocks[current].exit->at};
                return false;
            }
        }

        inline Derived& lowerer() { return static_cast<Derived&>(*this); }

        inline Place consumed(ExprID id) {
            auto p = expression(id);
            implicitCopy(id, p);
            return p;
        }

        inline Place captured(ExprID id, bool consume = false) {
            auto p = consume ? consumed(id) : expression(id);
            return snapshot(std::move(p), ast.exprs[id.index].source, consume);
        }

        inline bool mayDismantleSelf(const Place& place) const {
            return place.path.empty() && fn.locals[place.local].dismantlesSelf;
        }

        inline Place dismantleSelf(Place place, SourceRange at) {
            const bool running = fn.locals[place.local].destructorRunning;
            auto subject = value(types.table.valueType(place.type), "destructure-self", at, {{place, Access::Move}});
            fn.locals[subject.local].dismantlesSelf = true;
            fn.locals[subject.local].destructorRunning = running;
            return subject;
        }

        inline void observeDup(SourceRange at, ExprID operand, const Place& place, DupMode mode) {
            const auto& checked = info(operand);
            const auto& local = fn.locals[place.local];
            const bool redundant = (mode == DupMode::Implicit || mode == DupMode::Explicit)
                && checked.category == ValueCategory::Prvalue && place.type.index > TypeTable::inferred.index
                && local.temporary && local.owned && !local.global && !local.invalid && !indirect(place)
                && !protectedProjection(place, local, records, types.table)
                && std::ranges::none_of(place.path, [](const Projection& step) {
                    return step.kind == ProjectionKind::Element && !step.constantIndex;
                });
            if (definition) {
                if (redundant) fn.definitionDups.emplace_back(at, place.local);
                return;
            }
            const auto [entry, fresh] = program.redundantDups.try_emplace(at, redundant);
            if (!fresh) entry->second &= redundant;
        }

        inline Place expression(ExprID id) {
            const auto& typed = info(id);
            if (typed.type.index <= TypeTable::inferred.index) fn.complete = false;
            const auto at = ast.exprs[id.index].source;
            if (!open()) throw ExpressionExit{};
            const auto recordArms = [&] {
                if (!recordImplicitCopies) return false;
                auto branch = id;
                while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[branch.index].syntax)) branch = group->expression;
                return info(branch).instanceSelectedBranch;
            };
            if (typed.type == TypeTable::error || (definition && typed.type.index <= TypeTable::inferred.index && !recordArms())
                || index.files.at(ast.file)->hasError(at)) {
                fn.complete = false;
                return value(TypeTable::error, "invalid", at);
            }
            auto p = lower(id);
            if (types.table[typed.type].name == "^" || types.table[p.type].name == "^") end({ExitKind::Unreachable, at});
            if (!open()) throw ExpressionExit{};
            if (typed.instance && !fn.blocks[current].instructions.empty()) {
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
            const bool never = types.table[type].name == "^";
            Exit exit{ExitKind::Call, at, never ? std::vector<BlockID>{} : std::vector<BlockID>{block()}, std::move(operands), "operator",
                output, signature, ref, specialized};
            exit.inlineFrame = inlineFrame;
            const auto next = never ? current : exit.edges.front();
            end(std::move(exit));
            if (never) throw ExpressionExit{};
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
            const auto at = ast.exprs[id.index].source;
            auto result = local(primitive("bool"), {}, at, false, true, expressionScope.value_or(scopes.size() - 1));
            scopes.emplace_back();
            const auto saved = std::exchange(expressionScope, scopes.size() - 1);
            auto p = expression(id);
            if (auto target = info(id).condition)
                p = operatorCall(*target, primitive("bool"), at, {{p}}, info(id).conditionInstance);
            assign(result, "condition", at, {{p}});
            pop(at);
            expressionScope = saved;
            return result;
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
            fn.locals[p.local].writable = b != decls.end() && b->writable;
            assign(p, "global-place", at, {}, target);
            return p;
        }

        inline Place fold(ExprID id, const FoldExpr& syntax) {
            const auto at = ast.exprs[id.index].source;
            const auto& checked = info(id);
            const auto* operand = std::get_if<ExprID>(&syntax.operand);
            const auto& paths = checked.foldPatterns;
            if (paths.empty() && checked.constantBits) return value(checked.type, *checked.constantBits ? "true" : "false", at);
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
                auto result = temp(primitive("bool"), at);
                const auto skip = block(), done = block();
                for (std::size_t i = 0; i < paths.size(); ++i) {
                    InExpansion frame(expansionPath, paths[i]);
                    Place part;
                    if (i == 0) part = condition(*operand);
                    else if (!onPath([&] { part = condition(*operand); })) break;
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
            if (t.builtin == "comptime-value" && types.table[type].name == "void") return value(type, "unit", at);
            if ((t.numericLiteral || (std::holds_alternative<PathExpr>(s) && !t.target)) && t.constantBits) return value(type, "bits." + std::to_string(*t.constantBits), at);
            if (t.stringUnits) return stringLiteral(type, at, *t.stringUnits);
            if (t.builtin == "comptime-value" && t.constantBits) return value(type, "bits." + std::to_string(*t.constantBits), at);
            if (t.builtin == "comptime-value" && t.constantValue) return value(type, "comptime." + std::to_string(t.constantValue->index), at);
            if ((t.builtin == "fromBits" || t.builtin == "toBits") && std::holds_alternative<PathExpr>(s) && t.constantValue)
                return value(type, "comptime." + std::to_string(t.constantValue->index), at);
            if (t.builtin == "reflected-variant") return value(type, "variant", at, {}, t.target);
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
                auto field = m->member.name ? std::string(names.text(m->member.name->symbol)) : std::string{};
                if (m->handle && (t.builtin == "start" || t.builtin == "end")) field = t.builtin;
                else if (m->handle) {
                    const auto* declaration = t.target ? std::get_if<FieldDecl>(
                        &index.files.at(t.target->file)->ast.decls[t.target->declaration.index].syntax) : nullptr;
                    if (!declaration) {
                        fn.complete = false;
                        return temp(type, at);
                    }
                    const auto& name = declaration->fields[t.target->declarator].name;
                    if (!name) {
                        fn.complete = false;
                        return temp(type, at);
                    }
                    field = names.text(name->symbol);
                }
                if (t.target && t.target->fieldElement) field = t.target->fieldKey(field);
                if (!t.receiver.empty()) return value(type, "bound-method", at, {{base, Access::Address}}, t.target);
                const auto payload = t.target && std::holds_alternative<EnumDecl>(index.files.at(t.target->file)->ast.decls[t.target->declaration.index].syntax);
                Projection projection{payload ? ProjectionKind::Payload : ProjectionKind::Field, type, field};
                projection.dispatchSlot = t.dispatchSlot;
                projection.dispatchComponent = t.dispatchComponent;
                return project(base, std::move(projection));
            }
            const auto* writtenIndex = std::get_if<IndexExpr>(&s);
            if (const auto* i = writtenIndex ? writtenIndex : t.recoveredIndex ? &*t.recoveredIndex : nullptr) {
                if (t.builtin == "field-element") return expression(i->operand);
                if (t.packElement) if (auto p = bound(i->operand, t.packElement)) return *p;
                auto base = expression(i->operand);
                const auto& shape = types.table[types.table.valueType(base.type)];
                if (shape.form == TypeForm::Slice && !t.target) base = captureStorage(base, at);
                else if (shape.form == TypeForm::Pointer) base = snapshot(base, at);
                auto idx = captured(i->index);
                if ((shape.form == TypeForm::Array || shape.form == TypeForm::Slice) && !t.target) {
                    auto indexExpr = i->index;
                    while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[indexExpr.index].syntax)) indexExpr = group->expression;
                    if (std::holds_alternative<NameExpr>(ast.exprs[indexExpr.index].syntax))
                        if (const auto source = bound(indexExpr))
                            capturedIndices.emplace(idx.local, CapturedIndex{source->local, revisions[source->local]});
                }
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
                                : types.table.find({TypeForm::Closure, {}, {usize, types.table.valueType(base.type)}, {false}}).value();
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
                    base = project(base, {.kind = ProjectionKind::Dereference, .type = shape.parts.front(),
                        .writableVoidPointee = t.writableVoidPointee});
                return project(base, {ProjectionKind::Element, type, {}, idx.local, info(i->index).constantBits});
            }
            if (const auto* p = std::get_if<PrefixExpr>(&s)) {
                const std::string op(names.text(p->operation));
                auto arg = op == "!" && info(p->operand).condition ? condition(p->operand) : expression(p->operand);
                if (op == "*") return dereference(arg, at, t.writableVoidPointee);
                if (op == "~") {
                    if (types.table[type].name != "void" && type != TypeTable::deferred)
                        return value(type, "move", at, {{arg, Access::Move}});
                    emit({InstructionKind::Destroy, arg, at, "explicit"});
                    emit({InstructionKind::Void, arg, at});
                    return value(type, "unit", at);
                }
                if (t.target) return operatorCall(*t.target, type, at, {{arg}}, t.instance);
                if (op == "dup") {
                    const auto mode = types.duplication.find(types.table.valueType(arg.type));
                    observeDup(at, p->operand, arg, mode != types.duplication.end() ? mode->second : DupMode::Dependent);
                    if (mode != types.duplication.end() && mode->second == DupMode::Disabled)
                        ownershipError(at, "own.disabled-dup", "This type has `dup` disabled.", arg.local);
                }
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
                    auto result = temp(primitive("bool"), at);
                    auto lhs = condition(b->left);
                    const auto rhs = block(), skip = block(), done = block();
                    branch(lhs, op == "&&" ? rhs : skip, op == "&&" ? skip : rhs, at, info(b->left).constantBits);
                    current = skip;
                    assign(result, op == "&&" ? "false" : "true", at);
                    jump(done, at);
                    current = rhs;
                    onPath([&] { assign(result, "condition", at, {{condition(b->right)}}); });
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
                    if (op == ":=" && !indirect(src) && !indirect(dst)) ownershipError(at, "own.transfer-place",
                        "A transfer needs an indirect source or destination.", src.local, dst.local, "Use `=` here.");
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
                if (t.builtin == "void-comparison") return value(type, names.text(c->operation) == "==" ? "true" : "false", at);
                auto output = temp(type, at);
                Instruction compare{InstructionKind::Assign, output, at, std::string(names.text(c->operation)), std::move(args)};
                compare.elementEquality = t.elementEquality;
                emit(std::move(compare));
                return output;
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
            if (const auto* c = std::get_if<ConstructionExpr>(&s)) return aggregate(c->initializer);
            if (std::holds_alternative<InitializerExpr>(s)) return aggregate(id);
            if (const auto* p = std::get_if<PathExpr>(&s)) {
                const auto name = p->segment.name ? std::string(names.text(p->segment.name->symbol)) : "path";
                return value(type, "symbol." + name, at, {}, t.target);
            }

            if (const auto* c = std::get_if<IfExpr>(&s)) {
                if (t.selectedBranch && !c->label) {
                    if (info(c->head.condition).evaluatesConsumingMatch) condition(c->head.condition);
                    return expression(*t.selectedBranch);
                }
                return lowerer().conditional(id, c->head, c->thenBranch, c->otherwise);
            }
            if (const auto* m = std::get_if<MatchExpr>(&s)) {
                const bool grants = marker(m->scrutinee, "!");
                if (marker(m->scrutinee, "~")) {
                    auto subject = m->scrutinee;
                    while (const auto* g = std::get_if<GroupExpr>(&ast.exprs[subject.index].syntax)) subject = g->expression;
                    const auto operand = std::get<PrefixExpr>(ast.exprs[subject.index].syntax).operand;
                    auto place = expression(operand);
                    if (marker(operand, "!"))
                        ownershipError(at, "own.match-grant", "A consuming match cannot grant mutable access.", place.local);
                    const auto source = ast.exprs[subject.index].source;
                    auto input = mayDismantleSelf(place) ? dismantleSelf(place, source)
                        : value(info(subject).type, "move", source, {{place, Access::Move}});
                    return lowerer().match(id, input, m->body, true, grants);
                }
                auto place = expression(m->scrutinee);
                if (grants && std::ranges::none_of(t.patterns, [](const auto& pattern) { return pattern.binding.has_value(); }))
                    ownershipError(at, "own.match-grant", "A mutable match needs a payload binding.", place.local);
                return lowerer().match(id, place, m->body, info(m->scrutinee).category == ValueCategory::Prvalue, grants);
            }
            if (const auto* u = std::get_if<UnwrapExpr>(&s)) return lowerer().unwrap(id, *u);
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
                auto output = temp(type, at);
                Instruction closure{InstructionKind::Assign, output, at, "lambda." + std::to_string(id.index), std::move(inputs)};
                closure.lambdaExpansion = expansionPath;
                emit(std::move(closure));
                return output;
            }
            if (t.constantBits) return value(type, std::to_string(*t.constantBits), at);
            fn.complete = false;
            return value(type, "deferred", at);
        }

        inline Place dereference(Place p, SourceRange at, bool writableVoidPointee = false) {
            p = captureStorage(p, at);
            const auto& shape = types.table[types.table.valueType(p.type)];
            return project(p, {.kind = ProjectionKind::Dereference,
                .type = shape.parts.empty() ? TypeTable::deferred : shape.parts.front(), .writableVoidPointee = writableVoidPointee});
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

        inline Place aggregate(ExprID id) {
            const auto at = ast.exprs[id.index].source;
            const auto* init = std::get_if<InitializerExpr>(&ast.exprs[id.index].syntax);
            if (!init) return expression(id);
            const auto& checked = info(id);
            const auto type = types.table[checked.type].name == "^" ? checked.expected : checked.type;
            if (checked.constantValue && types.table[*checked.constantValue].emptySlice)
                return value(type, "comptime." + std::to_string(checked.constantValue->index), at);
            std::vector<Operand> values;
            std::string op = "aggregate";
            std::map<std::size_t, std::uint64_t> repeats;
            std::set<std::size_t> supplied, covered;
            const auto& shape = types.table[types.table.valueType(type)];
            const auto members = shape.declaration ? index.members.find(*shape.declaration) : index.members.end();
            const auto record = records.find(types.table.valueType(type));
            const auto* fields = members != index.members.end() && record != records.end() ? &record->second.fields : nullptr;
            std::vector<TypedInitializer> ordinary;
            if (!info(id).initializers)
                for (const auto& item : init->items) ordinary.push_back({item, expansionPath});
            const auto& items = info(id).initializers ? *info(id).initializers : ordinary;
            const auto lastSpread = std::ranges::find_if(items | std::views::reverse, [](const auto& item) { return item.item.spread; });
            std::uint64_t explicitCount = 0, position = 0;
            for (const auto& [item, path, first, count] : items) if (!item.spread) {
                explicitCount += count;
                if (fields) for (std::size_t i = first; i < first + count; ++i) {
                    supplied.insert(i);
                    if (!item.useDefault) covered.insert(i);
                }
            }
            for (const auto& [item, path, first, count] : items) {
                InExpansion frame(expansionPath, path);
                const auto start = position;
                if (!item.spread) position += count;
                if (item.spread && item.value && fields) {
                    auto src = expression(*item.value);
                    if (&item != &lastSpread->item) continue;
                    for (std::size_t i = 0; i < fields->size(); ++i) {
                        if (!init->named && (i < first || i >= first + count)) continue;
                        if (supplied.contains(i)) continue;
                        const auto& field = (*fields)[i];
                        auto part = project(src, {ProjectionKind::Field, field.type, field.name});
                        auto captured = snapshot(part, item.at.source, !implicitDup(part.type));
                        values.push_back(take(captured));
                        op += "." + field.name;
                        covered.insert(i);
                    }
                    continue;
                }
                if (item.spread && item.value && members != index.members.end()) {
                    expression(*item.value);
                    fn.complete = false;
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
                op += fields && first < fields->size() ? "." + (*fields)[first].name : ".item";
                if (item.spread) op += "-spread";
                if (item.repeat) {
                    op += "-repeat";
                    if (auto count = info(*item.repeat).constantBits) repeats.emplace(values.size(), *count);
                    values.push_back({captured(*item.repeat)});
                }
            }
            if (fields) {
                for (std::size_t i = 0; i < types.fieldsOf(type, members->second.fields).size(); ++i) {
                    if (covered.contains(i)) continue;
                    auto ref = types.fieldsOf(type, members->second.fields)[i];
                    const auto& field = std::get<FieldDecl>(index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax).fields[ref.declarator];
                    if (!field.name) continue;
                    if (!field.initializer) continue;
                    const auto init = *field.initializer;
                    const auto found = types.fieldDefaultInstances.find({types.table.valueType(type), ref.file, init.index});
                    const auto specialized = found == types.fieldDefaultInstances.end() ? std::nullopt : std::optional{found->second};
                    const auto element = specialized ? types.instances[*specialized].signature : types.files.at(ref.file).expressions[init.index].type;
                    auto p = defaultValue(ref, init, element, at, specialized);
                    op += "." + (*fields)[i].name;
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
            if (t.builtin == "compiler-error-if") return value(t.type, "unit", at);
            if (t.builtin == "compiler-error") {
                end({ExitKind::Unreachable, at});
                return temp(t.type, at);
            }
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
                        ownershipError(at, "own.receiver-marker", "A method receiver cannot be marked with `!`.", input.local, {},
                            "Call the method directly on its receiver.");
                    return value(t.type, "bitcast", at, {{input}});
                }
                const auto& arg = t.arguments->front();
                InExpansion frame(expansionPath, arg.expansion);
                auto input = expression(arg.value);
                if (info(arg.value).category == ValueCategory::Place && marker(arg.value, "!"))
                    ownershipError(arg.source, "own.view-marker", "This parameter takes an immutable view.", input.local, {}, "Remove `!`.");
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
            const auto region = temp(primitive("void"), at).local;
            std::optional<Place> frameSource;
            std::vector<std::pair<Place, SourceRange>> partialMoves;
            if (bound) {
                const auto receiver = callee.traitReceiver ? *callee.traitReceiver : member->operand;
                auto p = expression(receiver);
                if (member && member->dereference) p = dereference(p, at);
                if (types.table[types.table.valueType(t.type)].form == TypeForm::Iterator && callee.receiver != "~self") frameSource = p;
                if (marker(receiver, "!"))
                    ownershipError(at, "own.receiver-marker", "A method receiver cannot be marked with `!`.", p.local, {},
                        "Call the method directly on its receiver.");
                if (callee.receiver == "self!") emit({InstructionKind::Observe, p, at, "grant"});
                auto parts = contract(target, 0, p);
                const bool partial = !parts.empty();
                if (partial) {
                    holdContract(p, region, callee.receiver == "self!", parts, at);
                    for (auto& part : parts) partialMoves.emplace_back(std::move(part), at);
                } else hold(p, region, callee.receiver == "~self" ? "consume" : callee.receiver == "self!" ? "borrow-mut" : "borrow", at);
                if (target && !slots.empty()) {
                    slots[0] = Operand{p, partial ? Access::Address : callee.receiver == "~self" ? Access::Move : Access::Read,
                        at, callee.receiver != "~self"};
                }
                else args.push_back({p, Access::Read, at, callee.receiver != "~self"});
            }
            else if (!variant && !cCall && !direct && !qualifiedOperator && t.builtin != "enum-tag") {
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
            const auto& parameterSlots = callee.traitDeclaration && t.instance
                ? types.instances[*t.instance].parameterSlots : t.parameterSlots;
            for (const auto& arg : t.arguments ? *t.arguments : sourceArguments) {
                InExpansion frame(expansionPath, arg.expansion);
                const auto slot = arg.slot;
                const auto argument = arg.value;
                const auto sourceSlot = slot < parameterSlots.size() ? parameterSlots[slot] : slot;
                const bool marked = marker(argument, "~");
                const bool consume = cCall || variant || (callable && slot < sig.transfers.size() && sig.transfers[slot]);
                const bool partialSlot = target
                    && target->contracts
                    && sourceSlot < target->parameters.items.size()
                    && !target->parameters.items[sourceSlot].transfer
                    && target->parameters.items[sourceSlot].name
                    && std::ranges::any_of(target->contracts->items, [&](const auto& c) { return !c.path.empty() && c.path.front().symbol == target->parameters.items[sourceSlot].name->symbol; });
                const bool consumeMarker = marked && (consume || partialSlot);
                auto operand = argument;
                if (consumeMarker) {
                    while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[operand.index].syntax)) operand = group->expression;
                    operand = std::get<PrefixExpr>(ast.exprs[operand.index].syntax).operand;
                }
                auto p = iteratorArgument(operand, callable && !consume && !partialSlot);
                const auto dup = duplication(p.type);
                const bool acceptsMove = consume && (info(argument).category != ValueCategory::Place || dup == DupMode::Implicit);
                const bool mutableView = callable && slot + 1 < sig.parts.size() && !consume
                    && (types.table[sig.parts[slot + 1]].form == TypeForm::Mutable || t.mutableVoidParameter(slot));
                const bool place = info(operand).category == ValueCategory::Place || (!fn.locals[p.local].temporary && !consumeMarker);
                const bool needsCopy = (consume || partialSlot) && place && !marked;
                const bool dependentCopy = definition && needsCopy && !mutableView && dup == DupMode::Dependent;
                const bool granted = marker(operand, "!");
                if ((callable || variant) && !consume && place && granted != mutableView)
                    ownershipError(
                        arg.source,
                        "own.view-marker",
                        mutableView ? "This parameter takes a mutable view." : "This parameter takes an immutable view.",
                        p.local, {},
                        mutableView ? "Grant mutable access to this argument with `!`." : "Remove `!`."
                    );
                if (needsCopy && !dependentCopy && (mutableView || dup != DupMode::Implicit))
                    ownershipError(arg.source, "own.missing-void-marker", "This argument consumes a named place.", p.local, {}, "Mark it with `~`.");
                Operand input{p};
                if (needsCopy) implicitCopy(argument, p);
                // Any valid specialization copies this value. Check the source read now,
                // with all later argument effects confined to the temporary.
                if (dependentCopy) p = value(types.table.valueType(p.type), "capture-value", arg.source, {{p, Access::Read, arg.source}});
                if (partialSlot) {
                    if (needsCopy && dup == DupMode::Implicit) p = snapshot(p, arg.source, true);
                    input = {p, Access::Address, arg.source, true};
                    emit({InstructionKind::Observe, p, arg.source});
                    auto parts = contract(target, sourceSlot, p);
                    holdContract(p, region, mutableView, parts, arg.source);
                    for (auto& part : parts) partialMoves.emplace_back(std::move(part), arg.source);
                } else if (consumeMarker) {
                    hold(p, region, "consume", arg.source);
                    input = {p, Access::Move, arg.source};
                } else if (dependentCopy) {
                    input = {p};
                } else if (acceptsMove) {
                    p = snapshot(p, arg.source, true);
                    input = take(p);
                } else {
                    hold(p, region, mutableView ? "borrow-mut" : "borrow", arg.source);
                    // The callee may observe writes through another path, including through a global.
                    input = {p, Access::Read, arg.source, true};
                }
                if (slot < slots.size()) slots[slot] = input;
                else { fn.complete = false; args.push_back(input); }
            }
            for (const auto& [slot, argument] : callee.traitDefaults)
                if (slot < slots.size() && !slots[slot])
                    slots[slot] = take(value(sig.parts[slot + 1], "comptime." + std::to_string(argument.index), at));
            for (std::size_t i = 0; i < slots.size(); ++i) {
                const auto sourceSlot = i < parameterSlots.size() ? parameterSlots[i] : i;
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
            if (t.builtin == "enum-tag") {
                auto tag = value(t.type, "enum-tag", at, std::move(args));
                hold(resultSlot, region, "release", at);
                return tag;
            }
            hold(resultSlot, region, "release", at);
            for (const auto& [part, source] : partialMoves)
                emit({InstructionKind::Observe, part, source, "consume-part"});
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
            fn.blocks[current].exit->dispatchComponent = t.dispatchComponent;
            fn.blocks[current].exit->inlineFrame = inlineIterator == id && (direct || bound || qualifiedOperator) && !t.dispatchSlot;
            if (!never) {
                current = edges.front();
                if (frameSource) emit({InstructionKind::Observe, result, at, "frame-address", {{*frameSource}}});
            }
            return result;
        }
    };
} // namespace AOO::Frontend::MIR