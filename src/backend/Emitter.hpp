#pragma once

#include "GeneratorEmitter.hpp"

namespace AOO::Backend {
    struct Emitter : private GeneratorEmitter {
        using GeneratorEmitter::GeneratorEmitter;

    private:
        std::map<std::pair<Frontend::FileID, std::size_t>, std::size_t> constants;

        std::map<Frontend::MIR::LocalID, std::pair<bool, bool>> rangeEnds;

        inline bool rebindsLocal(const Frontend::MIR::Instruction& ins) const {
            using Frontend::MIR::InstructionKind;
            if (ins.kind != InstructionKind::Assign) return false;
            const auto& op = ins.operation;
            if (op == "global-place" || op == "capture") return true;
            const bool parameter = op == "parameter";
            if (!parameter && op != "payload-binding" && op != "iteration-binding") return false;
            const auto& local = body->locals[ins.place.local];
            return !local.owned || (parameter && local.destructorRunning);
        }

        inline void bindLocal(const Frontend::MIR::Instruction& ins, V* address) {
            assert(rebindsLocal(ins));
            assert(fixedLocals.empty() || !fixedLocals.at(ins.place.local));
            write(address, slots.at(ins.place.local));
        }

        inline bool fixedPlace(const Frontend::MIR::Place& place) {
            using Frontend::MIR::ProjectionKind;
            if (fixedLocals.empty() || !fixedLocals.at(place.local)) return false;
            auto owner = body->locals[place.local].type;
            for (const auto& part : place.path) {
                if (part.kind == ProjectionKind::Field && !part.dispatchSlot) {
                    const auto extent = layout.get(owner).size;
                    const auto size = layout.get(part.type).size;
                    const auto field = fieldOffset(owner, part.member);
                    if (field > extent || size > extent - field) return false;
                } else if (part.kind == ProjectionKind::Element && !part.index && part.constantIndex && !part.endIndex) {
                    const auto& base = shape(owner);
                    if (base.form != Frontend::TypeForm::Array || !base.length || *part.constantIndex >= *base.length
                        || types.valueType(part.type) != types.valueType(base.parts.front())) return false;
                } else return false;
                owner = part.type;
            }
            return types.valueType(owner) == types.valueType(place.type);
        }

        inline bool copyAggregate(const Frontend::MIR::Place& dst, const Frontend::MIR::Place& src, T* representation) {
            // Distinct fixed roots designate separate allocas. Every allowed
            // projection stays inside its own allocation.
            if (!(representation->isStructTy() || representation->isArrayTy()) || dst.local == src.local
                || types.valueType(dst.type) != types.valueType(src.type)
                || types.pointedTrait(src.type) != Frontend::TypeTable::deferred) return false;
            const auto size = layout.get(dst.type).size;
            if (!size || !fixedPlace(dst) || !fixedPlace(src)) return false;
            ir.CreateMemCpy(address(dst), llvm::Align(1), address(src), llvm::Align(1), size);
            return true;
        }

        struct GeneratorEntries {
            llvm::Function* initialize;
            llvm::Function* resume;
            llvm::Function* destroy;
        };

        std::map<std::size_t, GeneratorEntries> generators;

        inline std::pair<V*, V*> bounds(const Frontend::MIR::Place& range, const Frontend::MIR::Place& container) {
            auto v = load(range);
            auto [openStart, openEnd] = rangeEnds[range.local];
            bool sign = signedType(shape(range.type).parts.front());
            V* start = openStart ? static_cast<V*>(ir.getInt64(0)) : ir.CreateIntCast(ir.CreateExtractValue(v, 0), ir.getInt64Ty(), sign);
            V* end = openEnd ? length(container) : ir.CreateIntCast(ir.CreateExtractValue(v, 1), ir.getInt64Ty(), sign);
            return {start, end};
        }

        // Compare typed values. Padding and inactive payload bytes never participate.
        inline V* equal(ID id, ID other, V* left, V* right, const Frontend::ElementEquality& operators, std::size_t plan) {
            if (auto found = operators.find(id); found != operators.end()) {
                const auto& operation = found->second;
                return ir.CreateCall(reference(targets.at(key(operation.target, operation.instance))), {left, right});
            }
            const auto& t = shape(id);
            auto repr = type(id);
            if (unit(id)) return ir.getTrue();
            if (repr->isIntegerTy() || repr->isPointerTy()) return ir.CreateICmpEQ(read(repr, left), read(repr, right));
            if (repr->isFloatingPointTy()) return ir.CreateFCmpOEQ(read(repr, left), read(repr, right));
            if (t.form == Frontend::TypeForm::Function || types.pointedTrait(id) != Frontend::TypeTable::deferred) {
                auto a = read(repr, left), b = read(repr, right);
                return ir.CreateAnd(
                    ir.CreateICmpEQ(ir.CreateExtractValue(a, 0), ir.CreateExtractValue(b, 0)),
                    ir.CreateICmpEQ(ir.CreateExtractValue(a, 1), ir.CreateExtractValue(b, 1))
                );
            }

            auto [found, fresh] = equalityFunctions.try_emplace({id, other, plan});
            if (fresh) {
                auto* signature = llvm::FunctionType::get(ir.getInt1Ty(), {ir.getPtrTy(), ir.getPtrTy()}, false);
                auto* compare = llvm::Function::Create(signature, llvm::GlobalValue::InternalLinkage, "aoo.equal", mod);
                found->second = compare;
                const auto caller = ir.saveIP();
                ir.SetInsertPoint(llvm::BasicBlock::Create(mod.getContext(), "entry", compare));
                ir.CreateRet(aggregateEqual(id, other, compare->getArg(0), compare->getArg(1), operators, plan));
                ir.restoreIP(caller);
            }
            return ir.CreateCall(found->second, {left, right});
        }

        std::map<std::tuple<ID, ID, std::size_t>, llvm::Function*> equalityFunctions;
        std::vector<Frontend::ElementEquality> equalityPlans;

        inline V* aggregateEqual(ID id, ID other, V* left, V* right, const Frontend::ElementEquality& operators, std::size_t plan) {
            const auto& t = shape(id);
            auto* start = ir.GetInsertBlock();
            const auto block = [&](const char* name) { return llvm::BasicBlock::Create(mod.getContext(), name, start->getParent()); };
            auto done = block("equal.done");
            auto result = llvm::PHINode::Create(ir.getInt1Ty(), 2, "equal", done);
            if (t.form == Frontend::TypeForm::Array || t.form == Frontend::TypeForm::Slice) {
                const auto sequence = [&](ID typeID, V* address) -> std::pair<V*, V*> {
                    const auto& container = shape(typeID);
                    if (container.form == Frontend::TypeForm::Array) return {address, ir.getInt64(*container.length)};
                    auto* value = read(type(typeID), address);
                    return {ir.CreateExtractValue(value, 0), ir.CreateExtractValue(value, 1)};
                };
                const auto [a, length] = sequence(id, left);
                const auto [b, otherLength] = sequence(other, right);
                auto head = block("equal.element"), body = block("equal.compare");
                ir.CreateCondBr(ir.CreateICmpEQ(length, otherLength), head, done);
                result->addIncoming(ir.getFalse(), start);
                ir.SetInsertPoint(head);
                auto i = ir.CreatePHI(ir.getInt64Ty(), 2);
                i->addIncoming(ir.getInt64(0), start);
                ir.CreateCondBr(ir.CreateICmpEQ(i, length), done, body);
                result->addIncoming(ir.getTrue(), head);
                ir.SetInsertPoint(body);
                auto item = t.parts.front();
                auto same = equal(types.valueType(item), types.valueType(item), element(a, item, i), element(b, item, i), operators, plan);
                i->addIncoming(ir.CreateAdd(i, ir.getInt64(1)), ir.GetInsertBlock());
                result->addIncoming(ir.getFalse(), ir.GetInsertBlock());
                ir.CreateCondBr(same, head, done);
            }
            else if (t.form == Frontend::TypeForm::Nominal) {
                const auto& rec = mir.records.at(types.valueType(id));
                auto tagType = type(rec.tag.value());
                auto tag = read(tagType, left);
                auto tagged = block("equal.tag");
                ir.CreateCondBr(ir.CreateICmpEQ(tag, read(tagType, right)), tagged, done);
                result->addIncoming(ir.getFalse(), start);
                ir.SetInsertPoint(tagged);
                auto sw = ir.CreateSwitch(tag, done);
                result->addIncoming(ir.getTrue(), tagged);
                auto payload = layout.get(id).offsets[1];
                for (const auto& variant : rec.variants)
                    if (variant.payload != Frontend::TypeTable::deferred) {
                        auto test = block("equal.payload");
                        sw->addCase(llvm::ConstantInt::get(llvm::cast<llvm::IntegerType>(tagType), variant.tag), test);
                        ir.SetInsertPoint(test);
                        auto same = equal(variant.payload, variant.payload, offset(left, payload), offset(right, payload), operators, plan);
                        result->addIncoming(same, ir.GetInsertBlock());
                        ir.CreateBr(done);
                    }
            }
            else fail("unsupported equality for " + types.spelling(id));
            ir.SetInsertPoint(done);
            return result;
        }

        inline V* operation(std::string_view op, ID dst, const std::vector<Frontend::MIR::Operand>& in,
            const Frontend::ElementEquality& operators) {
            if (in.empty()) fail("missing operand for " + std::string(op));
            ID leftID = in[0].place.type;
            if ((op == "==" || op == "!=") && type(leftID)->isAggregateType()) {
                const auto plan = std::ranges::find(equalityPlans, operators) - equalityPlans.begin();
                if (plan == equalityPlans.size()) equalityPlans.push_back(operators);
                auto same = equal(leftID, in[1].place.type, address(in[0].place), address(in[1].place), operators, plan);
                return op == "!=" ? ir.CreateNot(same) : same;
            }
            V* a = load(in[0].place);
            V* b = in.size() > 1 ? load(in[1].place) : nullptr;
            bool compare = op == "==" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
            if (a->getType()->isPointerTy() && b && b->getType()->isIntegerTy() && (op == "+" || op == "-"))
                return element(a, shape(leftID).parts.front(), op == "-" ? ir.CreateNeg(b) : b);
            if (a->getType()->isPointerTy() && b && b->getType()->isPointerTy() && op == "-")
                return ir.CreatePtrDiff(type(shape(leftID).parts.front()), a, b);
            if (!compare && op != "!") {
                a = cast(a, leftID, dst);
                if (b) b = cast(b, in[1].place.type, dst);
            }
            else if (b && a->getType() != b->getType()) {
                if (a->getType()->isIntegerTy() && b->getType()->isIntegerTy() && a->getType()->getIntegerBitWidth() < b->getType()->getIntegerBitWidth())
                    a = cast(a, leftID, in[1].place.type);
                else b = cast(b, in[1].place.type, leftID);
            }
            bool fp = a->getType()->isFloatingPointTy(), sign = signedType(compare ? leftID : dst);
            if (op == "!" && types.pointedTrait(leftID) != Frontend::TypeTable::deferred) return ir.CreateNot(truth(a));
            if (op == "!") return a->getType()->isPointerTy() ? ir.CreateIsNull(a) : ir.CreateNot(a);
            if (op == "++" || op == "--") {
                V* one = fp ? static_cast<V*>(llvm::ConstantFP::get(a->getType(), 1)) : llvm::ConstantInt::get(a->getType(), 1);
                if (op == "++") return fp ? ir.CreateFAdd(a, one) : ir.CreateAdd(a, one);
                return fp ? ir.CreateFSub(a, one) : ir.CreateSub(a, one);
            }
            if (!b && op == "+") return a;
            if (!b && op == "-") return fp ? ir.CreateFNeg(a) : ir.CreateNeg(a);
            if (!b) fail("missing binary operand");
            if (op == "+") return fp ? ir.CreateFAdd(a, b) : ir.CreateAdd(a, b);
            if (op == "-") return fp ? ir.CreateFSub(a, b) : ir.CreateSub(a, b);
            if (op == "*") return fp ? ir.CreateFMul(a, b) : ir.CreateMul(a, b);
            if (op == "/") return fp ?
                ir.CreateFDiv(a, b)
                : sign ?
                    ir.CreateSDiv(a, b)
                    : ir.CreateUDiv(a, b);
            if (op == "%") return fp ?
                ir.CreateFRem(a, b)
                : sign ?
                    ir.CreateSRem(a, b)
                    : ir.CreateURem(a, b);
            if (op == "&") return ir.CreateAnd(a, b);
            if (op == "|") return ir.CreateOr(a, b);
            if (op == "^") return ir.CreateXor(a, b);
            if (op == "<<" || op == ">>") {
                auto amount = ir.CreateAnd(b, a->getType()->getIntegerBitWidth() - 1);
                return op == "<<" ?
                    ir.CreateShl(a, amount)
                    : sign ?
                        ir.CreateAShr(a, amount)
                        : ir.CreateLShr(a, amount);
            }
            if (!a->getType()->isIntegerTy() && !a->getType()->isPointerTy() && !fp) fail("unsupported aggregate operator " + std::string(op));
            if (op == "==") return fp ? ir.CreateFCmpOEQ(a, b) : ir.CreateICmpEQ(a, b);
            if (op == "!=") return fp ? ir.CreateFCmpUNE(a, b) : ir.CreateICmpNE(a, b);
            if (op == "<") return fp ?
                ir.CreateFCmpOLT(a, b)
                : sign ?
                    ir.CreateICmpSLT(a, b)
                    : ir.CreateICmpULT(a, b);
            if (op == "<=") return fp ?
                ir.CreateFCmpOLE(a, b)
                : sign ?
                    ir.CreateICmpSLE(a, b)
                    : ir.CreateICmpULE(a, b);
            if (op == ">") return fp ?
                ir.CreateFCmpOGT(a, b)
                : sign ?
                    ir.CreateICmpSGT(a, b)
                    : ir.CreateICmpUGT(a, b);
            if (op == ">=") return fp ?
                ir.CreateFCmpOGE(a, b)
                : sign ?
                    ir.CreateICmpSGE(a, b)
                    : ir.CreateICmpUGE(a, b);
            fail("unsupported MIR operation " + std::string(op));
        }

        inline V* check(const Frontend::MIR::Exit& e) {
            const auto& p = e.inputs[0].place;
            const auto& op = e.operation;
            if (op == "argument-overlap") {
                V* distinct = ir.getFalse();
                const auto index = [&](const auto& operand) {
                    const auto& place = operand.place;
                    return ir.CreateIntCast(load(place), ir.getInt64Ty(), signedType(place.type));
                };
                for (std::size_t i = 0; i < e.inputs.size(); i += 2)
                    distinct = ir.CreateOr(distinct, ir.CreateICmpNE(index(e.inputs[i]), index(e.inputs[i + 1])));
                return distinct;
            }
            if (op == "index-bounds") return ir.CreateICmpULT(ir.CreateIntCast(load(e.inputs[1].place), ir.getInt64Ty(), signedType(e.inputs[1].place.type)), length(p));
            if (op == "slice-bounds") {
                const auto& r = e.inputs[1].place;
                auto [a, b] = bounds(r, p);
                if (shape(r.type).form == Frontend::TypeForm::InclusiveRange && !rangeEnds[r.local].second)
                    return ir.CreateAnd(ir.CreateICmpULE(a, ir.CreateAdd(b, ir.getInt64(1))), ir.CreateICmpULT(b, length(p)));
                return ir.CreateAnd(ir.CreateICmpULE(a, b), ir.CreateICmpULE(b, length(p)));
            }
            const auto id = e.checkedType.value_or(p.type);
            auto a = cast(load(p), p.type, id);
            auto t = llvm::cast<llvm::IntegerType>(a->getType());
            auto b = e.inputs.size() > 1 ? cast(load(e.inputs[1].place), e.inputs[1].place.type, id) : llvm::ConstantInt::get(t, 1);
            if (op == "<<" || op == ">>") {
                auto count = load(e.inputs[1].place);
                return ir.CreateICmpULT(count, llvm::ConstantInt::get(count->getType(), t->getBitWidth()));
            }
            const bool sign = signedType(id);
            if (op == "/" || op == "%") {
                if (sign) {
                    auto min = llvm::ConstantInt::get(mod.getContext(), llvm::APInt::getSignedMinValue(t->getBitWidth()));
                    auto overflow = ir.CreateAnd(ir.CreateICmpEQ(a, min), ir.CreateICmpEQ(b, llvm::ConstantInt::getSigned(t, -1)));
                    auto next = llvm::BasicBlock::Create(mod.getContext(), "divide.check", function);
                    auto bad = llvm::BasicBlock::Create(mod.getContext(), "divide.overflow", function);
                    ir.CreateCondBr(overflow, bad, next);
                    ir.SetInsertPoint(bad);
                    abortAt("integer overflow");
                    ir.SetInsertPoint(next);
                }
                return ir.CreateIsNotNull(b);
            }
            llvm::Intrinsic::ID intrinsic;
            if (op == "+" || op == "++") intrinsic = sign ? llvm::Intrinsic::sadd_with_overflow : llvm::Intrinsic::uadd_with_overflow;
            else if (op == "-" || op == "--") {
                intrinsic = sign ? llvm::Intrinsic::ssub_with_overflow : llvm::Intrinsic::usub_with_overflow;
                if (op == "-" && e.inputs.size() == 1) {
                    b = a;
                    a = llvm::ConstantInt::get(t, 0);
                }
            }
            else if (op == "*") intrinsic = sign ? llvm::Intrinsic::smul_with_overflow : llvm::Intrinsic::umul_with_overflow;
            else fail("unknown arithmetic check");
            return ir.CreateNot(ir.CreateExtractValue(ir.CreateBinaryIntrinsic(intrinsic, a, b), 1));
        }

        inline void instruction(const Frontend::MIR::Instruction& ins) {
            if (ins.kind == Frontend::MIR::InstructionKind::Destroy && needsDrop(ins.place.type)
                && (!ins.place.path.empty() || !inlineBuiltins.contains(ins.place.local))) {
                site = ins.at;
                llvm::BasicBlock* done{};
                if (ins.ifLive) {
                    auto active = block("drop.live");
                    done = block("drop.skip");
                    ir.CreateCondBr(read(ir.getInt1Ty(), liveFlags.at(ins.place.local)), active, done);
                    ir.SetInsertPoint(active);
                }
                bool self = body->locals[ins.place.local].destructorRunning && ins.place.path.empty();
                drop(ins.place.type, address(ins.place), ins.destroyRoot, ins.destructionParts, self);
                if (done) { ir.CreateBr(done); ir.SetInsertPoint(done); }
            }
            if (ins.kind == Frontend::MIR::InstructionKind::Void || ins.kind == Frontend::MIR::InstructionKind::Dead) setLive(ins.place, false);
            if (ins.kind != Frontend::MIR::InstructionKind::Assign) return;
            moved(ins.inputs);
            setLive(ins.place, true);
            site = ins.at;
            const auto& dst = ins.place;
            const auto& op = ins.operation;
            const auto& args = ins.inputs;
            const auto id = dst.type;
            const auto& t = shape(id);
            auto T = type(id);
            V* v{};
            if (op == "global-place" && ins.target) {
                const auto ref = *ins.target;
                if (cABI.hasGlobal(ref)) {
                    bindLocal(ins, cABI.globalAddress(ref));
                    return;
                }
                auto key = std::tuple{ref.file, ref.declaration.index, ref.declarator};
                bindLocal(ins, globalStorage(key, id));
                return;
            }
            if (op == "capture") {
                const auto& offsets = layout.get(body->signature).offsets;
                bindLocal(ins, offset(function->getArg(0), offsets.at(++capture) - offsets[1]));
                return;
            }
            if (op == "parameter") {
                auto incoming = function->getArg(parameter++);
                if (rebindsLocal(ins)) {
                    bindLocal(ins, incoming);
                    return;
                }
                if (unit(id)) return;
                v = read(T, incoming);
            }
            else if (op == "unit" || op == "void" || op == "symbol.void") v = llvm::Constant::getNullValue(T);
            else if (op == "true" || op == "symbol.true") v = ir.getTrue();
            else if (op == "false" || op == "symbol.false") v = ir.getFalse();
            else if (op.starts_with("comptime.")) {
                auto* constant = constantStorage(ID{number(std::string_view(op).substr(9))});
                if (constant->getType() == T) v = constant;
                else {
                    auto* storage = new llvm::GlobalVariable(mod, constant->getType(), true, llvm::GlobalValue::PrivateLinkage, constant, "comptime");
                    storage->setAlignment(llvm::Align(layout.get(id).alignment));
                    if (auto* initial = resolveImport(constant, storage); initial != constant) {
                        storage->setConstant(false);
                        storage->setInitializer(initial);
                    }
                    v = read(T, storage);
                }
            }
            else if (op == "string-literal") {
                auto container = t.form == Frontend::TypeForm::Nullable ? shape(t.parts.front()) : t;
                auto unitType = type(container.parts.front());
                std::vector<llvm::Constant*> units;
                for (auto unit : ins.stringUnits) units.push_back(llvm::ConstantInt::get(unitType, unit));
                if (container.form == Frontend::TypeForm::Pointer) units.push_back(llvm::ConstantInt::get(unitType, 0));
                auto chars = llvm::ConstantArray::get(llvm::ArrayType::get(unitType, units.size()), units);
                if (container.form == Frontend::TypeForm::Array) {
                    // All zero-length arrays share the backend's zero-byte array type.
                    v = container.length == 0 && units.empty() ? llvm::Constant::getNullValue(T) : chars;
                }
                else {
                    auto data = new llvm::GlobalVariable(mod, chars->getType(), true, llvm::GlobalValue::PrivateLinkage, chars, "literal");
                    if (container.form == Frontend::TypeForm::Slice) {
                        v = ir.CreateInsertValue(llvm::PoisonValue::get(T), data, 0);
                        v = ir.CreateInsertValue(v, ir.getInt64(units.size()), 1);
                    }
                    else v = data;
                }
            }
            else if (ins.layoutType) {
                const auto& object = layout.get(*ins.layoutType);
                v = bits(T, op == "size" ? object.size : object.alignment);
            }
            else if (op.starts_with("bits.")) v = bits(T, number(std::string_view(op).substr(5)));
            else if (!op.empty() && op.front() >= '0' && op.front() <= '9') v = bits(T, number(op));
            else if (op == "copy" || op == "read" || op == "move" || op == "capture-value" || op == "destructure-self"
                || op == "as" || op == "widen" || op == "removeMutability" || op == "nullable" || op == "??" || op == "dup") {
                const auto& p = args.at(0).place;
                if (rangeEnds.contains(p.local)) rangeEnds[dst.local] = rangeEnds.at(p.local);
                if (op == "dup") drop(p.type, address(p), true, {}, false, true);
                if ((op == "copy" || op == "read" || op == "move" || op == "capture-value" || op == "destructure-self" || op == "dup")
                    && copyAggregate(dst, p, T)) return;
                v = cast(load(p), p.type, id);
            }
            else if (op == "enum-tag") v = enumTagValue(ir, T, address(args.at(0).place));
            else if (op == "bitcast") v = ir.CreateBitCast(load(args.at(0).place), T);
            else if (op == "success") {
                const auto& source = args.at(0).place;
                v = shape(source.type).form == Frontend::TypeForm::Nullable ?
                    load(source)
                    : read(T, offset(address(source), layout.get(source.type).offsets[1]));
            }
            else if (op == "&" && args.size() == 1) v = address(args.front().place);
            else if (op == "condition") v = truth(load(args.at(0).place));
            else if (op.starts_with("aggregate")) {
                aggregate(ins);
                return;
            }
            else if (op.starts_with("lambda.")) {
                v = closureAddress(lambdas.at({body->source.file, number(std::string_view(op).substr(7)), body->instance, ins.lambdaExpansion}));
                if (!t.captures.empty()) {
                    auto storage = address(dst);
                    write(v, storage);
                    for (std::size_t i = 0; i < t.captures.size(); ++i) {
                        const auto& source = args.at(i).place;
                        write(cast(load(source), source.type, t.captures[i]), offset(storage, layout.get(id).offsets[i + 1]));
                    }
                    return;
                }
            }
            else if (op == "constant" && ins.constant) v = ir.CreateCall(reference(constants.at({ins.constant->first, ins.constant->second.index})));
            else if (op.starts_with("range")) {
                bool start = op.find("open-start") != op.npos, end = op.find("open-end") != op.npos;
                rangeEnds[dst.local] = {start, end};
                v = llvm::Constant::getNullValue(T);
                if (!start) v = ir.CreateInsertValue(v, cast(load(args[0].place), args[0].place.type, t.parts.front()), 0);
                if (!end) {
                    const auto& p = args[start ? 0 : 1].place;
                    v = ir.CreateInsertValue(v, cast(load(p), p.type, t.parts.front()), 1);
                }
            }
            else if (op == "slice") {
                const auto& base = args.at(0).place;
                const auto& r = args.at(1).place;
                auto [first, last] = bounds(r, base);
                const auto& range = shape(r.type);
                const bool inclusive = range.form == Frontend::TypeForm::InclusiveRange && !rangeEnds[r.local].second;
                auto* count = ir.CreateSub(last, first);
                if (inclusive) count = ir.CreateAdd(count, ir.getInt64(1));
                if (shape(base.type).form == Frontend::TypeForm::Pointer) {
                    auto* reversed = signedType(range.parts.front()) ? ir.CreateICmpSGT(first, last) : ir.CreateICmpUGT(first, last);
                    count = ir.CreateSelect(reversed, ir.getInt64(0), count);
                }
                v = ir.CreateInsertValue(llvm::PoisonValue::get(T), element(data(base), t.parts.front(), first), 0);
                v = ir.CreateInsertValue(v, count, 1);
            }
            else if (op == "array-expansion") {
                auto& part = args[0].place.path.back();
                auto stride = layout.get(part.type).size;
                if (!stride) return;
                ir.CreateMemCpy(offset(address(dst), *part.constantIndex * stride), llvm::MaybeAlign(1), address(args[0].place), llvm::MaybeAlign(1), (*part.endIndex - *part.constantIndex) * stride);
                return;
            }
            else if (op == "variant" || (op.starts_with("symbol.") && t.form == Frontend::TypeForm::Nominal && ins.target)) {
                auto& member = variant(id, *ins.target);
                const auto& rec = mir.records.at(types.valueType(id));
                const auto& storage = layout.get(id);
                auto ptr = address(dst);
                if (storage.size > 32) ir.CreateMemSet(ptr, ir.getInt8(0), storage.size, llvm::Align(1));
                else write(llvm::Constant::getNullValue(T), ptr);
                if (!unit(*rec.tag)) write(bits(type(*rec.tag), member.tag), ptr);
                if (!args.empty() && !unit(args[0].place.type)) write(load(args[0].place), offset(ptr, storage.offsets[1]));
                return;
            }
            else if (op == "payload-binding" || op == "iteration-binding") {
                if (rebindsLocal(ins)) {
                    bindLocal(ins, address(args[0].place));
                    return;
                }
                if (copyAggregate(dst, args[0].place, T)) return;
                v = load(args[0].place);
            }
            else if (op == "iterator") v = createBuiltinIterator(ins);
            else if (op.starts_with("symbol.") && ins.target) {
                if (cABI.hasFunction(*ins.target)) v = cABI.functionAddress(*ins.target);
                else if (auto it = targets.find(key(*ins.target, ins.instance)); it != targets.end()) v = closureAddress(it->second);
                else fail("missing function " + op);
            }
            else v = operation(op, id, args, ins.elementEquality);
            if (!v || v->getType() != T) fail("inconsistent MIR result for " + op);
            if (!unit(id)) write(v, address(dst));
        }

        inline void dispatch(const Frontend::MIR::Exit& e) {
            if (e.operation == "iterator-next") {
                iteratorNext(e);
                return;
            }
            auto& p = e.inputs.at(0).place;
            auto form = shape(p.type).form;
            auto addr = address(p);
            auto rec = mir.records.find(types.valueType(p.type));
            auto tag = rec != mir.records.end() && rec->second.tag ? read(type(*rec->second.tag), addr) : load(p);
            if (e.operation == "unwrap") {
                V* valid{};
                if (form == Frontend::TypeForm::Nullable) valid = truth(tag);
                else if (rec != mir.records.end()) {
                    valid = ir.getFalse();
                    for (const auto& variant : rec->second.variants)
                        if (!variant.failure)
                            valid = ir.CreateOr(valid, ir.CreateICmpEQ(tag, llvm::ConstantInt::get(tag->getType(), variant.tag)));
                }
                else fail("invalid unwrap type");
                ir.CreateCondBr(valid, blocks[e.edges[0]], blocks[e.edges[1]]);
                return;
            }
            auto fallback = llvm::BasicBlock::Create(mod.getContext(), "match.default", function);
            auto test = ir.GetInsertBlock();
            ir.SetInsertPoint(fallback);
            ir.CreateUnreachable();
            ir.SetInsertPoint(test);
            for (std::size_t i = 0; i < e.edges.size(); ++i) {
                std::string_view label = e.labels.at(i);
                if (label.empty()) {
                    fallback = blocks[e.edges[i]];
                    continue;
                }
                auto target = blocks[e.edges[i]];
                V* isMatch{};
                auto constant = [&](std::uint64_t n) { return llvm::ConstantInt::get(tag->getType(), n); };
                if (label.starts_with("variant.")) {
                    if (rec == mir.records.end()) fail("variant switch has no tag");
                    auto v = std::ranges::find_if(
                        rec->second.variants,
                        [&](const auto& member) {
                            const auto ref = member.declaration;
                            return label == "variant." + std::to_string(ref.file) + "." + std::to_string(ref.declaration.index) + "." + std::to_string(ref.declarator);
                        }
                    );
                    if (v == rec->second.variants.end()) fail("unknown match variant");
                    isMatch = ir.CreateICmpEQ(tag, constant(v->tag));
                }
                else if (auto dots = label.find(".."); dots != label.npos) {
                    auto lo = label.substr(0, dots), hi = label.substr(dots + 2);
                    bool inclusive = hi.starts_with('=');
                    if (inclusive) hi.remove_prefix(1);
                    V* ok = ir.getTrue();
                    if (!lo.empty()) ok = signedType(p.type) ? ir.CreateICmpSGE(tag, constant(number(lo))) : ir.CreateICmpUGE(tag, constant(number(lo)));
                    if (!hi.empty()) {
                        auto end = constant(number(hi));
                        auto below = signedType(p.type) ? (inclusive ? ir.CreateICmpSLE(tag, end) : ir.CreateICmpSLT(tag, end)) : (inclusive ? ir.CreateICmpULE(tag, end) : ir.CreateICmpULT(tag, end));
                        ok = ir.CreateAnd(ok, below);
                    }
                    isMatch = ok;
                }
                else isMatch = ir.CreateICmpEQ(tag, constant(number(label)));
                auto next = llvm::BasicBlock::Create(mod.getContext(), "match.next", function);
                ir.CreateCondBr(isMatch, target, next);
                ir.SetInsertPoint(next);
            }
            ir.CreateBr(fallback);
        }

        inline void call(const Frontend::MIR::Exit& e) {
            if (e.operation == "iterator-resume") { iteratorResume(e); return; }
            auto result = e.result->type;
            V* value{};
            if (e.operation == "c-call" || e.operation == "c-variadic") {
                std::vector<V*> addresses{address(*e.result)};
                std::vector<ID> arguments;
                for (const auto& input : e.inputs) {
                    addresses.push_back(address(input.place));
                    arguments.push_back(input.place.type);
                }
                ir.CreateCall(cABI.call(*e.target, arguments), addresses);
            }
            else if (e.operation == "dispatch") {
                const auto& receiver = e.inputs.front().place;
                auto pointer = receiver;
                pointer.path.pop_back();
                pointer.type = pointer.path.empty() ? body->locals[pointer.local].type : pointer.path.back().type;
                auto* table = read(ir.getPtrTy(), offset(address(pointer), 8));
                if (e.dispatchComponent) table = read(ir.getPtrTy(), offset(table, *e.dispatchComponent * 8));
                auto* method = read(ir.getPtrTy(), offset(table, *e.dispatchSlot * 8));
                std::vector<V*> args;
                for (const auto& input : e.inputs) args.push_back(address(input.place));
                value = ir.CreateCall(signature(result, args.size()), method, args);
            }
            else if (e.operation == "len" || e.operation == "ptr") {
                const auto& p = e.inputs.at(0).place;
                value = e.operation == "len" ? length(p) : data(p);
            }
            else {
                llvm::Function* direct{};
                std::optional<std::size_t> callee;
                if (e.target) {
                    auto it = targets.find(key(*e.target, e.instance));
                    if (it != targets.end()) {
                        direct = reference(it->second);
                        callee = it->second;
                    }
                }
                const auto skip = e.operation == "invoke" ? 1u : 0u;
                std::vector<V*> args;
                for (std::size_t i = skip; i < e.inputs.size(); ++i) args.push_back(address(e.inputs[i].place));
                if (direct) {
                    if (e.inlineFrame && callee && mir.functions[*callee].generatorReturn) {
                        const auto& plan = framePlan(*callee);
                        if (auto* storage = frameStorage(e.result->local, plan.size, plan.alignment)) {
                            direct = generatorEntries(*callee).initialize;
                            args.push_back(storage);
                        }
                    }
                    value = ir.CreateCall(direct, args);
                }
                else if (skip) {
                    const auto& callee = e.inputs[0].place;
                    auto sig = types.valueType(callee.type);
                    auto callable = read(ir.getPtrTy(), address(callee));
                    const auto& calleeType = types[sig];
                    if (calleeType.form == Frontend::TypeForm::Function) {
                        auto closure = calleeType;
                        closure.form = Frontend::TypeForm::Closure;
                        const auto compatible = types.find(closure);
                        auto* storage = read(ir.getPtrTy(), offset(address(callee), layout.get(sig).offsets[1]));
                        auto* group = offset(storage, layout.functionBlockPrefix().offsets[2]);
                        if (compatible && mir.cClosures.contains(*compatible)) {
                            auto* native = block("invoke.c");
                            auto* captured = block("invoke.captured");
                            auto* done = block("invoke.done");
                            ir.CreateCondBr(ir.CreateIsNull(storage), native, captured);
                            ir.SetInsertPoint(native);
                            callClosure(*compatible, callable, args, address(*e.result));
                            ir.CreateBr(done);
                            ir.SetInsertPoint(captured);
                            args.insert(args.begin(), group);
                            auto* call = ir.CreateCall(signature(result, args.size()), callable, args);
                            if (!unit(result)) write(call, address(*e.result));
                            ir.CreateBr(done);
                            ir.SetInsertPoint(done);
                        }
                        else {
                            group = ir.CreateSelect(ir.CreateIsNull(storage), llvm::ConstantPointerNull::get(ir.getPtrTy()), group);
                            args.insert(args.begin(), group);
                            value = ir.CreateCall(signature(result, args.size()), callable, args);
                        }
                    }
                    else if (mir.cClosures.contains(sig)) callClosure(sig, callable, args, address(*e.result));
                    else {
                        V* group = llvm::ConstantPointerNull::get(ir.getPtrTy());
                        if (!calleeType.captures.empty()) group = offset(address(callee), layout.get(sig).offsets[1]);
                        args.insert(args.begin(), group);
                        value = ir.CreateCall(signature(result, args.size()), callable, args);
                    }
                }
                else fail("called function has no native definition");
            }
            if (value && !unit(result)) write(value, address(*e.result));
            if (e.edges.empty()) ir.CreateUnreachable();
            else ir.CreateBr(blocks[e.edges[0]]);
        }

        inline void exit(const Frontend::MIR::Exit& e) {
            site = e.at;
            switch (e.kind) {
                case Frontend::MIR::ExitKind::Jump: ir.CreateBr(blocks[e.edges[0]]); break;
                case Frontend::MIR::ExitKind::Branch: ir.CreateCondBr(truth(load(e.inputs[0].place)), blocks[e.edges[0]], blocks[e.edges[1]]); break;
                case Frontend::MIR::ExitKind::Check: ir.CreateCondBr(check(e), blocks[e.edges[0]], blocks[e.edges[1]]); break;
                case Frontend::MIR::ExitKind::Switch: dispatch(e); break;
                case Frontend::MIR::ExitKind::Call: call(e); break;
                case Frontend::MIR::ExitKind::Return:
                    if (generatorFrame) {
                        if (!e.inputs.empty()) write(load(e.inputs[0].place), function->getArg(2));
                        setState(generatorFrame, finished);
                        ir.CreateRet(ir.getInt8(returned));
                    }
                    else if (unit(body->result)) ir.CreateRetVoid();
                    else if (e.inputs.empty()) fail("missing return value");
                    else ir.CreateRet(load(e.inputs[0].place));
                    break;
                case Frontend::MIR::ExitKind::Panic: {
                    auto& op = e.operation;
                    abortAt(op == "index-bounds" ?
                        "index out of bounds"
                        : op == "argument-overlap" ?
                            "overlapping arguments"
                        : op == "slice-bounds" ?
                            "slice out of bounds"
                            : op == "/" || op == "%" ?
                                "division by zero"
                                : op == "<<" || op == ">>" ?
                                    "shift out of range"
                                    : "integer overflow");
                    break;
                }
                case Frontend::MIR::ExitKind::Unreachable: ir.CreateUnreachable(); break;
                case Frontend::MIR::ExitKind::Yield:
                    if (!e.inputs.empty()) write(load(e.inputs.front().place), function->getArg(1));
                    setState(generatorFrame, static_cast<std::uint32_t>(e.edges.front()));
                    ir.CreateRet(ir.getInt8(yielded));
                    break;
                case Frontend::MIR::ExitKind::GeneratorStart:
                    fail("generator creation entry emitted as a resumption block");
            }
        }

        inline GeneratorEntries generatorEntries(std::size_t index) {
            if (auto found = generators.find(index); found != generators.end()) return found->second;
            auto* factory = reference(index);
            const auto stem = factory->getName().str();
            const GeneratorEntries entries{
                llvm::Function::Create(signature(mir.functions[index].result, factory->arg_size() + 1),
                    llvm::GlobalValue::InternalLinkage, stem + ".init", mod),
                llvm::Function::Create(resumeSignature(), llvm::GlobalValue::InternalLinkage, stem + ".resume", mod),
                llvm::Function::Create(destroySignature(), llvm::GlobalValue::InternalLinkage, stem + ".destroy", mod)
            };
            generators.emplace(index, entries);
            return entries;
        }

        inline void frameLocals(V* frame, const FramePlan& plan, bool initialize) {
            slots.assign(body->locals.size(), nullptr);
            liveFlags.clear();
            for (const auto& [id, locations] : plan.locals) {
                auto* slot = offset(frame, locations.first);
                if (initialize) write(offset(frame, locations.second), slot);
                slots[id] = slot;
            }
            for (const auto& [id, at] : plan.live) {
                auto* flag = offset(frame, at);
                if (initialize) write(ir.getFalse(), flag);
                liveFlags.emplace(id, flag);
            }
            if (initialize) return;
            for (Frontend::MIR::LocalID id = 0; id < slots.size(); ++id) if (!slots[id]) {
                const auto& local = body->locals[id];
                auto* storage = stackSlot(type(local.type), layout.get(local.type).alignment);
                slots[id] = stackSlot(ir.getPtrTy(), 8);
                write(storage, slots[id]);
            }
            for (const auto& block : body->blocks) for (const auto& op : block.instructions)
                if (op.ifLive && needsDrop(op.place.type) && !liveFlags.contains(op.place.local)) {
                    auto* flag = stackSlot(ir.getInt1Ty(), 1);
                    write(ir.getFalse(), flag);
                    liveFlags.emplace(op.place.local, flag);
                }
        }

        inline void emitGenerator(std::size_t index) {
            const auto entries = generatorEntries(index);
            const auto& plan = framePlan(index);
            auto* factory = functions[index];
            function = factory;
            ir.SetInsertPoint(block("entry"));
            auto* allocated = heapFrame(plan.size);
            std::vector<V*> args;
            for (auto& argument : factory->args()) args.push_back(&argument);
            args.push_back(allocated);
            ir.CreateCall(entries.initialize, args);
            write(ir.getTrue(), offset(allocated, heapOffset));
            ir.CreateRet(allocated);

            function = entries.initialize;
            ir.SetInsertPoint(block("entry"));
            auto* initial = function->getArg(static_cast<unsigned>(function->arg_size() - 1));
            frameHeader(initial, entries.resume, entries.destroy, false);
            frameLocals(initial, plan, true);
            const auto& start = body->blocks.front();
            for (const auto& op : start.instructions) instruction(op);
            ir.CreateRet(initial);

            function = entries.destroy;
            ir.SetInsertPoint(block("entry"));
            auto* dead = function->getArg(0);
            auto* cleanup = block("cleanup");
            auto* release = block("release");
            ir.CreateCondBr(ir.CreateICmpEQ(state(dead), ir.getInt32(finished)), release, cleanup);
            ir.SetInsertPoint(cleanup);
            ir.CreateCall(entries.resume, {dead, nullPointer(), nullPointer(), ir.getTrue()});
            ir.CreateBr(release);
            ir.SetInsertPoint(release);
            releaseFrame(dead);
            ir.CreateRetVoid();

            function = entries.resume;
            generatorFrame = function->getArg(0);
            ir.SetInsertPoint(block("entry"));
            frameLocals(generatorFrame, plan, false);
            auto* previous = state(generatorFrame);
            setState(generatorFrame, running);
            blocks.push_back(nullptr); // Creation has already executed block zero.
            for (std::size_t n = 1; n < body->blocks.size(); ++n)
                blocks.push_back(llvm::BasicBlock::Create(mod.getContext(), "bb" + std::to_string(n), function));
            auto* invalid = block("invalid.state");
            auto* dispatch = ir.CreateSwitch(previous, invalid);
            const auto addState = [&](std::uint32_t state, const Frontend::MIR::Exit& exit) {
                auto* select = block("iterator.state");
                dispatch->addCase(ir.getInt32(state), select);
                ir.SetInsertPoint(select);
                ir.CreateCondBr(function->getArg(3), blocks.at(exit.edges[1]), blocks.at(exit.edges[0]));
            };
            addState(0, *start.exit);
            for (const auto& b : body->blocks) if (b.exit->kind == Frontend::MIR::ExitKind::Yield)
                addState(static_cast<std::uint32_t>(b.exit->edges.front()), *b.exit);
            ir.SetInsertPoint(invalid);
            ir.CreateUnreachable();
            for (std::size_t n = 1; n < blocks.size(); ++n) {
                ir.SetInsertPoint(blocks[n]);
                for (const auto& op : body->blocks[n].instructions) instruction(op);
                const auto& term = *body->blocks[n].exit;
                moved(term.inputs);
                if (term.result) setLive(*term.result, true);
                if (term.iteratorReturn) setLive(*term.iteratorReturn, true);
                exit(term);
            }
        }

        inline void emitBody(std::size_t i) {
            bodyIndex = i;
            body = &mir.functions[i];
            function = functions[i];
            parameter = body->lambda && !shape(body->signature).captures.empty();
            capture = 0;
            blocks.clear();
            slots.clear();
            fixedLocals.clear();
            liveFlags.clear();
            rangeEnds.clear();
            generatorFrame = nullptr;
            inlineBuiltins.clear();
            for (const auto& block : body->blocks) for (const auto& op : block.instructions)
                if (op.inlineFrame && op.operation == "iterator")
                    inlineBuiltins.emplace(op.place.local, types.valueType(op.inputs.front().place.type));
            site = body->locals.front().at;
            if (!body->complete) fail("MIR for '" + body->name + "' requires a later language phase");
            if (body->generatorReturn) { emitGenerator(i); return; }
            fixedLocals.assign(body->locals.size(), true);
            for (const auto& block : body->blocks) for (const auto& op : block.instructions)
                if (rebindsLocal(op)) fixedLocals.at(op.place.local) = false;
            auto entry = llvm::BasicBlock::Create(mod.getContext(), "entry", function);
            ir.SetInsertPoint(entry);
            for (const auto& b : body->blocks) for (const auto& op : b.instructions)
                if (op.ifLive && needsDrop(op.place.type) && !liveFlags.contains(op.place.local)) {
                    auto flag = ir.CreateAlloca(ir.getInt1Ty());
                    write(ir.getFalse(), flag);
                    liveFlags[op.place.local] = flag;
                }
            for (std::size_t id = 0; id < body->locals.size(); ++id) {
                const auto& local = body->locals[id];
                site = local.at;
                auto storage = ir.CreateAlloca(type(local.type), nullptr, local.name);
                storage->setAlignment(llvm::Align(layout.get(local.type).alignment));
                if (fixedLocals[id]) slots.push_back(storage);
                else {
                    auto pointer = ir.CreateAlloca(ir.getPtrTy());
                    write(storage, pointer);
                    slots.push_back(pointer);
                }
            }
            for (std::size_t n = 0; n < body->blocks.size(); ++n) blocks.push_back(llvm::BasicBlock::Create(mod.getContext(), "bb" + std::to_string(n), function));
            ir.CreateBr(blocks.front());
            for (std::size_t n = 0; n < blocks.size(); ++n) {
                ir.SetInsertPoint(blocks[n]);
                for (const auto& op : body->blocks[n].instructions) instruction(op);
                const auto& term = *body->blocks[n].exit;
                moved(term.inputs);
                if (term.result) setLive(*term.result, true);
                if (term.iteratorReturn) setLive(*term.iteratorReturn, true);
                exit(term);
            }
        }

    public:
        inline void run(bool executable) {
            llvm::Function* main{};
            bool exportedEntry = false;
            functions.resize(mir.functions.size());
            generatorResidents.resize(mir.functions.size());
            for (std::size_t i = 0; i < mir.functions.size(); ++i) {
                const auto& f = mir.functions[i];
                if (f.generatorReturn) for (const auto& block : f.blocks)
                    generatorResidents[i].insert(block.exit->suspendedLocals.begin(), block.exit->suspendedLocals.end());
                if (f.initializer) constants.emplace(std::pair{f.source.file, f.initializer->index}, i);
                else if (f.lambda) lambdas.emplace(std::tuple{f.source.file, f.lambda->index, f.instance, f.lambdaExpansion}, i);
                else targets.emplace(key(f.source, f.instance), i);
                if (f.entry) {
                    main = reference(i);
                    exportedEntry = f.cExport;
                }
                if (f.cExport) closureAddress(i);
            }
            for (std::size_t i = 0; i < pending.size(); ++i) emitBody(pending[i]);
            if (!main) {
                if (executable) throw std::runtime_error("an executable requires i32 main() in a file without a module declaration");
                return;
            }
            if (exportedEntry) return;
            if (mod.getNamedValue("main")) throw std::runtime_error("C symbol 'main' conflicts with the executable entry wrapper");
            auto sig = llvm::FunctionType::get(ir.getInt32Ty(), {ir.getInt32Ty(), ir.getPtrTy()}, false);
            auto wrapper = llvm::Function::Create(sig, llvm::GlobalValue::ExternalLinkage, "main", mod);
            ir.SetInsertPoint(llvm::BasicBlock::Create(mod.getContext(), "entry", wrapper));
            saveProcessArgument(ir, wrapper->getArg(0), "aoo.argc");
            saveProcessArgument(ir, wrapper->getArg(1), "aoo.argv");
            ir.CreateRet(ir.CreateCall(main));
        }
    };
} // namespace AOO::Backend