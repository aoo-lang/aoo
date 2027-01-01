#pragma once

#include <span>

#include "ExpressionLowerer.hpp"
#include "syntax/generators.hpp"

namespace AOO::Frontend::MIR {
    struct Lowerer : private ExpressionLowerer<Lowerer> {
        friend struct ExpressionLowerer<Lowerer>;
        using ExpressionLowerer::ExpressionLowerer;

    private:
        struct UnwrappingHead {
            Place subject;
            std::vector<LocalID> temporaries;
        };

        inline Place unwrapSubject(Place source, SourceRange at) {
            const auto record = program.records.find(types.table.valueType(source.type));
            if (record != program.records.end() && record->second.destructor) {
                if (mayDismantleSelf(source)) return dismantleSelf(source, at);
                ownershipError(at, "own.destructor-field", "Cannot unwrap a value whose type has a destructor.", source.local);
                fn.complete = false;
                const auto invalid = temp(source.type, at);
                fn.locals[invalid.local].invalid = true;
                return invalid;
            }
            return snapshot(source, at, true);
        }

        inline Place unwrapPayload(Place tagged, SemanticTypeID payload, SourceRange at) {
            if (types.table[types.table.valueType(tagged.type)].form == TypeForm::Nullable)
                return value(payload, "success", at, {take(tagged)});
            return project(tagged, {ProjectionKind::Payload, payload});
        }

        inline UnwrappingHead unwrappingHead(ExprID expressionID) {
            scopes.emplace_back();
            const auto saved = std::exchange(expressionScope, scopes.size() - 1);
            auto subject = unwrapSubject(expression(expressionID), ast.exprs[expressionID.index].source);
            auto temporaries = std::move(scopes.back());
            scopes.pop_back();
            expressionScope = saved;
            return {std::move(subject), std::move(temporaries)};
        }

        inline void body(BodySyntax b, std::optional<Place> dst, std::size_t tempScope) {
            if (const auto* stmt = std::get_if<StmtID>(&b)) statement(*stmt);
            else {
                auto id = std::get<ExprID>(b);
                const auto at = ast.exprs[id.index].source;
                auto saved = std::exchange(expressionScope, expressionScope.value_or(tempScope));
                onPath([&] {
                    auto p = dst && types.table[dst->type].name != "void" ? consumed(id) : expression(id);
                    if (dst && types.table[dst->type].name != "void") assign(*dst, "copy", at, {take(p)});
                    else emit({InstructionKind::Observe, p, at});
                });
                expressionScope = saved;
            }
        }

        inline CleanupSite bodyEnd(BodySyntax body, CleanupKind kind = CleanupKind::ScopeEnd) const {
            if (const auto* stmt = std::get_if<StmtID>(&body)) {
                const auto& node = ast.stmts[stmt->index];
                return {node.source, std::holds_alternative<ExpressionBodyStmt>(node.syntax) ? CleanupKind::Arrow : kind};
            }
            return {ast.exprs[std::get<ExprID>(body).index].source, CleanupKind::Arrow};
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
            if (types.table[payload].name == "void") assign(binding, "unit", at);
            else assign(binding, "copy", at, {{unwrapPayload(tagged, payload, at), Access::Move}});
        }

        template<typename ID>
        inline Place conditional(ID id, const ConditionHead& head, BodySyntax yesBody, std::optional<BodySyntax> noBody) {
            const auto at = head.at.source;
            SemanticTypeID type = primitive("void");
            if constexpr (std::is_same_v<ID, ExprID>) type = info(id).type;
            if (types.table[type].name == "^") type = primitive("void");
            auto result = temp(type, at);
            if (types.table[type].name == "void") assign(result, "unit", at);
            if (const auto chosen = info(head.condition).compileTimeBranch) {
                if (info(head.condition).evaluatesConsumingMatch) condition(head.condition);
                const auto done = block();
                controls.push_back({{id}, done, {}, scopes.size(), result});
                scopes.emplace_back();
                if (*chosen) body(yesBody, result, scopes.size() - 2);
                else if (noBody) body(*noBody, result, scopes.size() - 2);
                pop(at, *chosen ? std::optional{bodyEnd(yesBody)} : noBody ? std::optional{bodyEnd(*noBody)} : std::nullopt);
                jump(done, at);
                controls.pop_back();
                current = done;
                return result;
            }
            const auto yes = block(), no = block(), done = block();
            auto joined = [&] {
                if constexpr (std::is_same_v<ID, ExprID>) return ast.exprs[id.index].source;
                else return ast.stmts[id.index].source;
            }();
            if (joined.end > joined.begin) joined.begin = joined.end - 1;
            fn.blocks[done].mergeAt = joined;
            std::optional<UnwrappingHead> unwrapped;
            if (head.name) {
                unwrapped = unwrappingHead(head.condition);
                end({ExitKind::Switch, at, {yes, no}, {{unwrapped->subject}}, "unwrap", {}, {}, {}, {}, {"success", "failure"}});
            } else branch(condition(head.condition), yes, no, at);
            controls.push_back({{id}, done, {}, scopes.size(), result});
            current = yes;
            scopes.emplace_back();
            if (unwrapped) {
                bindUnwrapped(head, unwrapped->subject);
                cleanupLocals(unwrapped->temporaries, head.at.source);
            }
            body(yesBody, result, scopes.size() - 2);
            pop(at, bodyEnd(yesBody));
            jump(done, at);
            current = no;
            scopes.emplace_back();
            if (unwrapped) cleanupLocals(unwrapped->temporaries, head.at.source);
            if (noBody) body(*noBody, result, scopes.size() - 2);
            pop(at, noBody ? std::optional{bodyEnd(*noBody)} : std::nullopt);
            jump(done, at);
            controls.pop_back();
            current = done;
            return result;
        }

        static inline std::string variantLabel(DeclarationRef ref) {
            return "variant." + std::to_string(ref.file) + "." + std::to_string(ref.declaration.index) + "." + std::to_string(ref.declarator);
        }

        inline std::string patternLabel(PatternID id, const TypedPattern* pattern) const {
            if (pattern && pattern->variant) return variantLabel(*pattern->variant);
            const auto* p = std::get_if<OperandPattern>(&ast.patterns[id.index].syntax);
            if (!p) return "?";
            const auto bits = [&](ExprID e) { const auto n = info(e).constantBits; return n ? std::to_string(*n) : "?"; };
            if (const auto* r = std::get_if<RangeExpr>(&ast.exprs[p->expression.index].syntax))
                return (r->first ? bits(*r->first) : "") + (r->inclusive ? "..=" : "..") + (r->last ? bits(*r->last) : "");
            return bits(p->expression);
        }

        inline std::optional<Place> matchPayload(const TypedPattern& pattern, Place subject, bool owned, bool grants, std::size_t scope) {
            if (!pattern.binding) return {};
            const auto* bound = binding(*pattern.binding);
            if (!bound) return {};
            auto src = project(subject, {ProjectionKind::Payload, pattern.payload});
            const auto payload = local(bound->type, std::string(names.text(bound->name)), bound->site, owned, false, scope);
            fn.locals[payload.local].writable = grants && !owned;
            assign(payload, "payload-binding", bound->site, {Operand{src, owned ? Access::Move : Access::Read}});
            return payload;
        }

        inline Place match(ExprID id, Place subject, const MatchBody& m, bool owned, bool grants = false) {
            const auto& t = info(id);
            const auto selectedPayload = [&](std::size_t scope) -> std::optional<Place> {
                if (!t.selectedMatch || !t.selectedMatch->pattern) return {};
                const auto selected = std::ranges::find(t.patterns, *t.selectedMatch->pattern, &TypedPattern::pattern);
                if (selected == t.patterns.end()) return {};
                const auto payload = matchPayload(*selected, subject, owned, grants, scope);
                if (payload) for (const auto& pattern : t.patterns)
                    if (pattern.arm == selected->arm && pattern.binding) locals[pattern.binding->begin] = payload->local;
                return payload;
            };
            if (t.selectedBranch && !std::get<MatchExpr>(ast.exprs[id.index].syntax).label
                && types.table[t.type].name != "void") {
                selectedPayload(expressionScope.value_or(scopes.size() - 1));
                return expression(*t.selectedBranch);
            }
            const auto type = types.table[t.type].name == "^" ? primitive("void") : t.type;
            auto result = temp(type, m.at.source);
            if (types.table[type].name == "void") assign(result, "unit", m.at.source);
            const auto entry = current, done = block();
            Exit sw{ExitKind::Switch, m.at.source, {}, {{subject}}, "match"};
            controls.push_back({{id}, done, {}, scopes.size(), result});
            for (std::size_t i = 0; i < m.arms.size(); ++i) {
                if (t.selectedMatch && t.selectedMatch->arm != i) continue;
                const auto& arm = m.arms[i];
                const auto armBlock = t.selectedMatch ? entry : block();
                if (arm.otherwise) { sw.edges.push_back(armBlock); sw.labels.emplace_back(); }
                current = armBlock;
                scopes.emplace_back();
                std::optional<Place> payload;
                if (t.selectedMatch) selectedPayload(scopes.size() - 1);
                else for (auto patternID : arm.patterns) {
                    const auto found = std::ranges::find(t.patterns, patternID, &TypedPattern::pattern);
                    const auto* pattern = found == t.patterns.end() ? nullptr : &*found;
                    sw.edges.push_back(armBlock);
                    sw.labels.push_back(patternLabel(patternID, pattern));
                    if (pattern && pattern->binding) {
                        if (!payload) payload = matchPayload(*pattern, subject, owned, grants, scopes.size() - 1);
                        if (payload) locals[pattern->binding->begin] = payload->local;
                    }
                }
                body(arm.body, result, scopes.size() - 2);
                pop(arm.at.source, bodyEnd(arm.body));
                jump(done, arm.at.source);
            }
            controls.pop_back();
            if (!t.selectedMatch) {
                current = entry;
                if (sw.edges.empty()) end({ExitKind::Unreachable, m.at.source});
                else end(std::move(sw));
            }
            current = done;
            return result;
        }

        inline Place returnValue(ExprID id) {
            return types.table[fn.bodyResult()].name == "void" ? expression(id) : consumed(id);
        }

        inline void finishReturn(std::optional<Place> p, SourceRange at, std::optional<CleanupSite> site = {}) {
            // An illegal ordinary return in a ^ body has already been diagnosed.
            // Never manufacture an assignment to a result slot with no values.
            if (types.table[fn.bodyResult()].name == "^") {
                if (open()) end({ExitKind::Unreachable, at});
                return;
            }
            if (p && types.table[fn.bodyResult()].name != "void") assign(resultSlot, "copy", at, {take(*p)});
            cleanup(0, at, site);
            Exit exit{ExitKind::Return, at};
            if (p && types.table[fn.bodyResult()].name != "void") exit.inputs.push_back({resultSlot, Access::Move});
            end(std::move(exit));
        }

        inline void leave(std::optional<ControlTarget> target, bool continuing, std::optional<Place> value, SourceRange at,
            std::optional<CleanupSite> site = {}) {
            for (const auto& c : std::views::reverse(controls)) if (target && c.target.node == target->node) {
                if (c.result && value) assign(*c.result, "copy", at, {take(*value)});
                cleanup(c.depth, at, site);
                if (recordCleanupSites && site && !continuing && c.step && open())
                    if (const auto* id = std::get_if<StmtID>(&c.target.node))
                        if (const auto* loop = std::get_if<ForStmt>(&ast.stmts[id->index].syntax))
                            fn.cleanupEdges.emplace_back(current, std::pair{*site, bodyEnd(loop->body, CleanupKind::LoopEnd)});
                jump(continuing ? c.step.value_or(c.done) : c.done, at);
                return;
            }
            fn.complete = false;
            end({ExitKind::Unreachable, at});
        }

        inline void forwardUnwrap(Place subject, const TypedExpression& checked, SourceRange at) {
            if (types.table[subject.type].form == TypeForm::Nullable) {
                finishReturn(value(fn.bodyResult(), "void", at), at, CleanupSite{at, CleanupKind::Handler});
                return;
            }
            const auto entry = current;
            Exit sw{ExitKind::Switch, at, {}, {{subject}}, "match"};
            for (const auto& failure : checked.forwardedFailures) {
                current = block();
                sw.edges.push_back(current);
                sw.labels.push_back(variantLabel(failure.variant));
                scopes.emplace_back();
                const auto saved = std::exchange(expressionScope, scopes.size() - 1);
                std::vector<Operand> args;
                if (types.table[failure.payload].name != "void") {
                    auto payload = project(subject, {ProjectionKind::Payload, failure.payload});
                    args.push_back(take(convert(payload, at, failure.conversions)));
                }
                finishReturn(value(fn.bodyResult(), "variant", at, std::move(args), failure.variant), at, CleanupSite{at, CleanupKind::Handler});
                scopes.pop_back();
                expressionScope = saved;
            }
            current = entry;
            if (sw.edges.empty()) end({ExitKind::Unreachable, at});
            else end(std::move(sw));
        }

        inline Place unwrap(ExprID id, const UnwrapExpr& u) {
            const auto at = ast.exprs[id.index].source;
            const auto& t = info(id);
            auto result = temp(t.type, at);
            const auto enclosing = expressionScope.value_or(scopes.size() - 1);
            auto operand = expression(u.operand);
            scopes.emplace_back();
            auto saved = std::exchange(expressionScope, scopes.size() - 1);
            auto src = unwrapSubject(operand, ast.exprs[u.operand.index].source);
            expressionScope = enclosing;
            const auto success = block(), failed = block(), done = block();
            end({ExitKind::Switch, at, {success, failed}, {{src}}, "unwrap", {}, {}, {}, {}, {"success", "failure"}});
            current = success;
            const bool hasPayload = types.table[t.type].name != "void";
            if (hasPayload) assign(result, "copy", at, {{unwrapPayload(src, t.type, at), Access::Move}});
            else assign(result, "unit", at);
            jump(done, at);
            current = failed;
            onPath([&] {
                if (u.handler.block) {
                    controls.push_back({{id}, done, {}, scopes.size(), result});
                    statement(*u.handler.block);
                    controls.pop_back();
                    if (!hasPayload) assign(result, "unit", at);
                }
                else if (u.handler.match) assign(result, "copy", at, {take(match(id, src, *u.handler.match, true))});
                else if (u.handler.action) {
                    const auto op = names.text(*u.handler.action);
                    if (op == "return") {
                        if (u.handler.forwardFailure) forwardUnwrap(src, t, u.handler.at.source);
                        else finishReturn(u.handler.value ? std::optional{expression(*u.handler.value)} : std::nullopt, at,
                            CleanupSite{u.handler.at.source, CleanupKind::Handler});
                    } else if (op == "break" || op == "continue") {
                        const auto v = u.handler.value ? std::optional{expression(*u.handler.value)} : std::nullopt;
                        leave(t.exit, op == "continue", v, at, CleanupSite{u.handler.at.source, CleanupKind::Handler});
                    }
                }
                else if (u.handler.value) assign(result, "copy", at, {take(consumed(*u.handler.value))});
            });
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
                    if (transfer && !indirect(v)) ownershipError(item.at.source, "own.transfer-place",
                        "A transfer initializer needs an indirect source.", v.local, {}, "Use `=` here.");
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
                if (d.positional && m != index.members.end() && i < types.fieldsOf(src.type, m->second.fields).size()) {
                    auto ref = types.fieldsOf(src.type, m->second.fields)[i];
                    const auto& f = std::get<FieldDecl>(index.files.at(ref.file)->ast.decls[ref.declaration.index].syntax).fields[ref.declarator];
                    if (f.name) part.member = ref.fieldKey(names.text(f.name->symbol));
                } else if (d.positional) part = {ProjectionKind::Element, p.type, {}, {}, i};
                assign(p, "copy", name->at.source, {take(project(src, part))});
            }
        }

        inline void packLoop(StmtID id, const ForStmt& loop, const IteratorFor& head, const TypedStatement& checked) {
            const auto at = ast.stmts[id.index].source;
            auto iterable = head.iterable;
            if (const auto* marker = std::get_if<PostfixExpr>(&ast.exprs[iterable.index].syntax)) iterable = marker->operand;
            while (const auto* group = std::get_if<GroupExpr>(&ast.exprs[iterable.index].syntax)) iterable = group->expression;
            std::optional<Place> owner;
            const auto& pack = types.table[info(iterable).type];
            const auto* member = std::get_if<MemberExpr>(&ast.exprs[iterable.index].syntax);
            if (member && member->member.name && checked.runtimePack) {
                owner = expression(member->operand);
                if (member->dereference) owner = dereference(*owner, at);
            }
            const auto done = block();
            for (std::size_t i = 0; i < *checked.packIterations; ++i) {
                const auto next = block();
                auto path = expansionPath;
                path.emplace_back(at.begin, i);
                InExpansion frame(expansionPath, std::move(path));
                controls.push_back({{id}, done, next, scopes.size(), {}});
                scopes.emplace_back();
                if (checked.runtimePack && head.name) {
                    auto element = bound(iterable, i);
                    if (owner && i < pack.parts.size()) {
                        const auto key = DeclarationRef::elementKey(names.text(member->member.name->symbol), i);
                        element = project(*owner, {ProjectionKind::Field, pack.parts[i], key});
                    }
                    if (element) {
                        auto p = declare(*head.name, scopes.size() - 1, false);
                        fn.locals[p.local].iterationView = true;
                        fn.locals[p.local].packElementView = *element;
                        assign(p, "iteration-binding", head.at.source, {{*element}});
                    }
                    else fn.complete = false;
                }
                statement(loop.body);
                pop(at, bodyEnd(loop.body, CleanupKind::Iteration));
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
            const auto head = block(), bodyBlock = block(), step = c && c->step ? block() : head, done = block();
            if (step != head) fn.blocks[step].beforeLoopPost = true;
            jump(head, at);
            current = head;
            std::optional<Place> nextItem;
            std::optional<UnwrappingHead> unwrapped;
            const auto loopDepth = scopes.size();
            controls.push_back({{id}, done, step, loopDepth, {}});
            bool entersBody = true;
            if (conditionExpr) {
                const auto expr = *conditionExpr;
                entersBody = onPath([&] {
                    const auto no = block();
                    if (unwrap) {
                        unwrapped = unwrappingHead(expr);
                        end({ExitKind::Switch, at, {bodyBlock, no}, {{unwrapped->subject}}, "unwrap", {}, {}, {}, {}, {"success", "failure"}});
                        current = no;
                        cleanupLocals(unwrapped->temporaries, unwrap->at.source);
                        jump(done, at);
                    } else {
                        scopes.emplace_back();
                        auto p = condition(expr);
                        const auto yes = block();
                        branch(p, yes, no, at, info(expr).constantBits);
                        current = yes; cleanup(loopDepth, at); jump(bodyBlock, at);
                        current = no; pop(at); jump(done, at);
                    }
                });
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
            current = bodyBlock;
            if (entersBody) {
                if (!iterator) scopes.emplace_back();
                if (unwrapped) {
                    bindUnwrapped(*unwrap, unwrapped->subject);
                    cleanupLocals(unwrapped->temporaries, unwrap->at.source);
                }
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
                pop(at, bodyEnd(f.body, CleanupKind::Iteration));
                const auto bodyEnd = ast.stmts[f.body.index].source;
                jump(step, {bodyEnd.file, bodyEnd.end - 1, bodyEnd.end});
            } else end({ExitKind::Unreachable, at});
            if (step != head) {
                current = step;
                scopes.emplace_back();
                onPath([&] { expression(*c->step); });
                pop(at);
                jump(head, ast.exprs[c->step->index].source);
            }
            controls.pop_back();
            current = done;
            pop(at, bodyEnd(f.body, CleanupKind::LoopEnd));
        }

        inline bool statement(StmtID id) {
            auto saved = std::exchange(expressionScope, std::nullopt);
            const bool evaluated = onPath([&] { lowerStatement(id); });
            expressionScope = saved;
            return evaluated;
        }

        inline std::span<const StmtID> lowerSequence(std::span<const StmtID> items, SourceRange& exit, bool& leftExpression) {
            while (!items.empty()) {
                const auto id = items.front();
                items = items.subspan(1);
                leftExpression = !statement(id);
                // A join block can be open even though all branches have exited.
                const auto* info = statementInfo(id);
                if (!open() || (info && types.table[info->type].name == "^")) {
                    exit = ast.stmts[id.index].source;
                    break;
                }
            }
            return items;
        }

        inline void checkUnreachable(std::span<const StmtID> items, SourceRange exit, bool leftExpression) {
            // Lower each disconnected sequence in isolation. Its locals and edges
            // must never become part of the executable function, even for a break
            // or continue targeting an enclosing loop.
            Lowerer tail(index, names, types, resolved, fn.source, fn.instance, {checkedArithmetic, recordImplicitCopies}, program, false, checkpoint);
            tail.fn.locals = fn.locals;
            tail.fn.result = fn.result;
            tail.fn.generatorReturn = fn.generatorReturn;
            tail.resultSlot = resultSlot;
            tail.locals = locals;
            tail.scopes = scopes;
            tail.incoming = InitializationAnalysis(fn, program, types.table, {}, checkpoint).afterExit(current, exit, incoming);
            while (!items.empty()) {
                if (checkpoint) checkpoint();
                const auto at = ast.stmts[items.front().index].source;
                bool nextExpression = false;
                items = tail.lowerSequence(items, exit, nextExpression);
                tail.end({ExitKind::Unreachable, at});
                if (!leftExpression) {
                    AccessAnalysis accesses(tail.fn, program, types.table);
                    InitializationAnalysis(tail.fn, program, types.table, {}, checkpoint).run(&tail.incoming, &accesses.run(checkpoint));
                } else {
                    const auto first = diagnostics.size();
                    InitializationAnalysis(tail.fn, program, types.table, {}, checkpoint).run(&tail.incoming);
                    const auto orphaned = diagnostics | std::views::drop(first);
                    diagnostics.erase(std::remove_if(orphaned.begin(), orphaned.end(), [](const Diagnostic& issue) {
                        return issue.code == "own.use-uninitialized" || issue.code == "own.use-void" || issue.code == "own.use-partial"
                            || issue.code == "own.merge-state" || issue.code == "own.transfer-live";
                    }), diagnostics.end());
                }
                leftExpression |= nextExpression;
                if (items.empty()) break;
                tail.incoming = InitializationAnalysis(tail.fn, program, types.table, {}, checkpoint).afterExit(tail.current, exit, std::move(tail.incoming));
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
                bool leftExpression = false;
                auto remaining = lowerSequence(b->statements, exit, leftExpression);
                if (!remaining.empty() && !definition) checkUnreachable(remaining, exit, leftExpression);
                if (b->hole) { fn.complete = false; end({ExitKind::Unreachable, at}); }
                pop(at, CleanupSite{at, CleanupKind::ScopeEnd});
                return;
            }
            const auto scope = scopes.size() - 1;
            scopes.emplace_back();
            const auto& s = node.syntax;
            if (const auto* r = std::get_if<ReturnStmt>(&s))
                finishReturn(r->value ? std::optional{returnValue(*r->value)} : std::nullopt, at, CleanupSite{at, CleanupKind::Return});
            else if (const auto* b = std::get_if<ExpressionBodyStmt>(&s))
                finishReturn(returnValue(b->expression), at, CleanupSite{at, CleanupKind::Arrow});
            else if (const auto* e = std::get_if<ExpressionStmt>(&s)) {
                auto p = expression(e->expression);
                emit({InstructionKind::Observe, p, at});
            }
            else if (const auto* e = std::get_if<ExpansionStmt>(&s)) {
                const auto* checked = statementInfo(id);
                if (!checked || !checked->packIterations) fn.complete = false;
                else for (std::size_t i = 0; i < *checked->packIterations && open(); ++i) {
                    auto path = expansionPath;
                    path.emplace_back(at.begin, i);
                    InExpansion frame(expansionPath, std::move(path));
                    scopes.emplace_back();
                    auto value = expression(e->pattern);
                    emit({InstructionKind::Observe, value, at});
                    pop(at);
                }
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
                const bool continuing = std::holds_alternative<ContinueStmt>(s);
                leave(stmt ? stmt->target : std::nullopt, continuing, p, at,
                    CleanupSite{at, continuing ? CleanupKind::Continue : CleanupKind::Break});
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
        inline Function initializer(ExprID id) {
            const auto at = ast.exprs[id.index].source;
            fn.name = "default." + std::to_string(id.index);
            fn.result = info(id).type;
            fn.initializer = id;
            resultSlot = local(fn.result, "$return", at, true, true, scopes.size());
            onPath([&] { finishReturn(returnValue(id), at); });
            return std::move(fn);
        }

        inline Function forwardPointer(ProgramTypes::PointerForwarding forwarding, SourceRange at) {
            fn.signature = instance->signature;
            const auto& signature = types.table[fn.signature];
            fn.result = signature.parts.front();
            const auto& method = std::get<FunctionDecl>(ast.decls[fn.source.declaration.index].syntax);
            fn.name = names.text(method.name->symbol);
            resultSlot = local(fn.result, "$return", at, true, true, scopes.size());
            std::vector<Operand> args;
            for (std::size_t i = 0; i < signature.transfers.size(); ++i) {
                auto p = local(signature.parts[i + 1], "$arg" + std::to_string(i), at, signature.transfers[i], false, 0);
                fn.locals[p.local].parameter = true;
                assign(p, "parameter", at);
                args.push_back({i == 0 ? dereference(p, at) : p, signature.transfers[i] ? Access::Move : Access::Read});
            }
            const bool never = types.table[fn.result].name == "^";
            std::vector<BlockID> edges;
            if (!never) edges.push_back(block());
            end({ExitKind::Call, at, edges, std::move(args), "dispatch", resultSlot, forwarding.dispatchSignature});
            fn.blocks[current].exit->dispatchSlot = forwarding.slot;
            if (!never) {
                current = edges.front();
                cleanup(0, at);
                Exit exit{ExitKind::Return, at};
                if (types.table[fn.result].name != "void") exit.inputs.push_back({resultSlot, Access::Move});
                end(std::move(exit));
            }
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

        inline std::optional<Function> run(std::optional<ExprID> lambda = {}, ExpansionPath path = {}) {
            const auto& node = ast.decls[fn.source.declaration.index];
            if (!lambda && fn.instance) {
                if (const auto it = types.pointerForwarding.find(*fn.instance); it != types.pointerForwarding.end())
                    return forwardPointer(it->second, node.source);
                if (const auto it = types.forwarding.find(*fn.instance); it != types.forwarding.end())
                    return forward(it->second, node.source);
            }
            const auto* function = std::get_if<FunctionDecl>(&node.syntax);
            const auto* destructor = std::get_if<DestructorDecl>(&node.syntax);
            const auto* op = std::get_if<OperatorDecl>(&node.syntax);
            const Parameters* params = nullptr;
            BodySyntax b;
            SemanticTypeID signature{};
            if (lambda) {
                expansionPath = std::move(path);
                const auto& expr = std::get<LambdaExpr>(ast.exprs[lambda->index].syntax);
                signature = info(*lambda).type;
                if (types.table[signature].form != TypeForm::Closure) return {};
                b = expr.body;
                params = &expr.parameters;
                fn.name = "lambda." + std::to_string(lambda->index);
                fn.lambda = lambda;
                fn.lambdaExpansion = expansionPath;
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
            if (instance) fn.complete &= !instance->incompleteChecks;
            else {
                const auto& checks = types.files.at(ast.file).incompleteChecks;
                const auto range = lambda ? ast.exprs[lambda->index].source : node.source;
                const auto first = checks.lower_bound({range.file, range.begin, 0});
                fn.complete &= first == checks.end() || first->begin >= range.end;
            }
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
                        fn.locals[parameter.local].writable |= pack->writable;
                        assign(parameter, "parameter", p.at.source);
                    }
                    continue;
                }
                auto parameter = declare(*p.name, 0, p.transfer);
                fn.locals[parameter.local].parameter = true;
                fn.locals[parameter.local].dismantlesSelf = p.receiver && p.transfer;
                if (!lambda) fn.locals[parameter.local].contract = contract(function, &p - params->items.data(), parameter, true);
                assign(parameter, "parameter", p.at.source);
            }
            if (!lambda && destructor && destructor->receiver) {
                auto receiver = declare(*destructor->receiver, 0, true);
                fn.locals[receiver.local].dismantlesSelf = true;
                fn.locals[receiver.local].destructorRunning = true;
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
            else onPath([&] { finishReturn(returnValue(std::get<ExprID>(b)), ast.exprs[std::get<ExprID>(b).index].source, bodyEnd(b)); });
            if (open()) {
                if (types.table[fn.bodyResult()].name == "void") finishReturn({}, node.source, bodyEnd(b));
                else end({ExitKind::Unreachable, node.source});
            }
            return std::move(fn);
        }
    };
} // namespace AOO::Frontend::MIR