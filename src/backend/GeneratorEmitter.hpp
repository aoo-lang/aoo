#pragma once

#include "ValueEmitter.hpp"

namespace AOO::Backend {
    struct GeneratorEmitter : ValueEmitter {
        using ValueEmitter::ValueEmitter;

    protected:
        inline V* heapFrame(std::uint64_t size) {
            const auto malloc = mod.getOrInsertFunction("malloc", llvm::FunctionType::get(ir.getPtrTy(), {ir.getInt64Ty()}, false));
            auto* frame = ir.CreateCall(malloc, {ir.getInt64(size)});
            guard(ir.CreateIsNull(frame), "iterator frame allocation failed");
            return frame;
        }

        inline void releaseFrame(V* frame) {
            auto* heap = block("iterator.free");
            auto* done = block("iterator.released");
            ir.CreateCondBr(read(ir.getInt1Ty(), offset(frame, heapOffset)), heap, done);
            ir.SetInsertPoint(heap);
            const auto free = mod.getOrInsertFunction("free", destroySignature());
            ir.CreateCall(free, {frame});
            ir.CreateBr(done);
            ir.SetInsertPoint(done);
        }

        inline void frameHeader(V* frame, llvm::Function* resume, llvm::Function* destroy, bool heap) {
            write(resume, offset(frame, resumeOffset));
            write(destroy, offset(frame, destroyOffset));
            setState(frame, 0);
            write(ir.getInt1(heap), offset(frame, heapOffset));
        }

        inline V* stackSlot(T* object, unsigned alignment) {
            llvm::IRBuilder<> entry(function->getEntryBlock().begin());
            auto* slot = entry.CreateAlloca(object);
            slot->setAlignment(llvm::Align(alignment));
            return slot;
        }

        inline V* frameStorage(Frontend::MIR::LocalID destination, std::uint64_t size, unsigned alignment) {
            if (!generatorFrame || !generatorResidents[bodyIndex].contains(destination)) return stackSlot(bytes(size), alignment);
            const auto& frames = framePlan(bodyIndex).inlineFrames;
            const auto found = frames.find(destination);
            return found == frames.end() ? nullptr : offset(generatorFrame, found->second);
        }

        static constexpr std::uint64_t builtinData = frameHeaderSize, builtinIndex = 32,
            builtinLimit = 40, builtinLast = 48, builtinItem = 56, builtinSize = 64;

        inline llvm::Function* builtinResume(ID id) {
            if (auto found = builtinResumes.find(id); found != builtinResumes.end()) return found->second;
            llvm::IRBuilderBase::InsertPointGuard keep(ir);
            auto* resume = llvm::Function::Create(resumeSignature(), llvm::GlobalValue::InternalLinkage, "aoo.iterator.builtin.resume", mod);
            builtinResumes.emplace(id, resume);
            auto* saved = std::exchange(function, resume);
            auto* frame = resume->getArg(0);
            ir.SetInsertPoint(block("entry"));
            auto* exhausted = block("exhausted");
            advanceBuiltin(id, frame, resume->getArg(1), exhausted);
            ir.CreateRet(ir.getInt8(yielded));
            ir.SetInsertPoint(exhausted);
            setState(frame, finished);
            ir.CreateRet(ir.getInt8(returned));
            function = saved;
            return resume;
        }

        inline void advanceBuiltin(ID id, V* frame, V* output, llvm::BasicBlock* exhausted) {
            const auto& source = shape(id);
            const bool range = source.form == Frontend::TypeForm::Range || source.form == Frontend::TypeForm::InclusiveRange;
            const bool inclusive = source.form == Frontend::TypeForm::InclusiveRange;
            const bool sign = range && signedType(source.parts.front());
            auto* index = read(ir.getInt64Ty(), offset(frame, builtinIndex));
            auto* limit = read(ir.getInt64Ty(), offset(frame, builtinLimit));
            auto* inside = inclusive
                ? ir.CreateAnd(ir.CreateNot(read(ir.getInt1Ty(), offset(frame, builtinLast))),
                    sign ? ir.CreateICmpSLE(index, limit) : ir.CreateICmpULE(index, limit))
                : sign ? ir.CreateICmpSLT(index, limit) : ir.CreateICmpULT(index, limit);
            auto* next = block("next");
            ir.CreateCondBr(inside, next, exhausted);
            ir.SetInsertPoint(next);
            V* item{};
            if (range) {
                item = offset(frame, builtinItem);
                write(ir.CreateIntCast(index, type(source.parts.front()), sign), item);
            } else {
                item = element(read(ir.getPtrTy(), offset(frame, builtinData)), source.parts.front(), index);
            }
            write(item, output);
            write(ir.CreateAdd(index, ir.getInt64(1)), offset(frame, builtinIndex));
            if (inclusive) write(ir.CreateICmpEQ(index, limit), offset(frame, builtinLast));
        }

        inline llvm::Function* builtinDestructor() {
            if (builtinDestroy) return builtinDestroy;
            llvm::IRBuilderBase::InsertPointGuard keep(ir);
            builtinDestroy = llvm::Function::Create(destroySignature(), llvm::GlobalValue::InternalLinkage, "aoo.iterator.builtin.destroy", mod);
            auto* saved = std::exchange(function, builtinDestroy);
            ir.SetInsertPoint(block("entry"));
            releaseFrame(builtinDestroy->getArg(0));
            ir.CreateRetVoid();
            function = saved;
            return builtinDestroy;
        }

        inline V* createBuiltinIterator(const Frontend::MIR::Instruction& ins) {
            const auto& p = ins.inputs.front().place;
            const auto id = types.valueType(p.type);
            auto* frame = ins.inlineFrame ? frameStorage(ins.place.local, builtinSize, 8) : nullptr;
            const bool heap = frame == nullptr;
            if (heap) frame = heapFrame(builtinSize);
            frameHeader(frame, builtinResume(id), builtinDestructor(), heap);
            const auto form = shape(id).form;
            if (form == Frontend::TypeForm::Range || form == Frontend::TypeForm::InclusiveRange) {
                auto* value = load(p);
                const bool sign = signedType(shape(id).parts.front());
                write(ir.CreateIntCast(ir.CreateExtractValue(value, 0), ir.getInt64Ty(), sign), offset(frame, builtinIndex));
                write(ir.CreateIntCast(ir.CreateExtractValue(value, 1), ir.getInt64Ty(), sign), offset(frame, builtinLimit));
                write(ir.getFalse(), offset(frame, builtinLast));
            } else {
                write(data(p), offset(frame, builtinData));
                write(ir.getInt64(0), offset(frame, builtinIndex));
                write(length(p), offset(frame, builtinLimit));
            }
            return frame;
        }

        inline V* resumeFrame(V* frame, V* output, V* result, bool direct) {
            checkRunning(frame, "resuming a running iterator");
            auto* exhausted = ir.CreateICmpEQ(state(frame), ir.getInt32(finished));
            if (direct) {
                guard(exhausted, "resuming a finished iterator");
                auto* resume = read(ir.getPtrTy(), offset(frame, resumeOffset));
                return ir.CreateCall(resumeSignature(), resume, {frame, output, result, ir.getFalse()});
            }
            auto* begin = ir.GetInsertBlock();
            auto* active = block("iterator.next");
            auto* done = block("iterator.status");
            ir.CreateCondBr(exhausted, done, active);
            ir.SetInsertPoint(active);
            auto* resume = read(ir.getPtrTy(), offset(frame, resumeOffset));
            auto* status = ir.CreateCall(resumeSignature(), resume, {frame, output, result, ir.getFalse()});
            ir.CreateBr(done);
            ir.SetInsertPoint(done);
            auto* merged = ir.CreatePHI(ir.getInt8Ty(), 2);
            merged->addIncoming(ir.getInt8(alreadyFinished), begin);
            merged->addIncoming(status, active);
            return merged;
        }

        inline void iteratorNext(const Frontend::MIR::Exit& e) {
            const auto& iterator = e.inputs.front().place;
            if (const auto builtin = inlineBuiltins.find(iterator.local); builtin != inlineBuiltins.end() && iterator.path.empty()) {
                advanceBuiltin(builtin->second, load(iterator), address(*e.result), blocks.at(e.edges[1]));
                ir.CreateBr(blocks.at(e.edges[0]));
                return;
            }
            auto* storage = e.iteratorReturn ? address(*e.iteratorReturn) : nullPointer();
            auto* status = resumeFrame(load(iterator), e.result ? address(*e.result) : nullPointer(), storage, false);
            if (e.iteratorReturn) {
                auto* dispatch = ir.CreateSwitch(status, blocks.at(e.edges[1]), 2);
                dispatch->addCase(ir.getInt8(yielded), blocks.at(e.edges[0]));
                dispatch->addCase(ir.getInt8(returned), blocks.at(e.edges[2]));
            } else ir.CreateCondBr(ir.CreateICmpEQ(status, ir.getInt8(yielded)), blocks.at(e.edges[0]), blocks.at(e.edges[1]));
        }

        inline void iteratorResume(const Frontend::MIR::Exit& e) {
            const auto& iterator = e.inputs.front().place;
            const auto& signature = shape(iterator.type);
            const auto& destination = *e.result;
            auto* frame = load(iterator);
            auto* target = address(destination);
            if (types.valueType(destination.type) == types.valueType(signature.parts.front())) {
                resumeFrame(frame, target, nullPointer(), true);
            } else {
                const auto& step = mir.records.at(types.valueType(destination.type));
                write(llvm::Constant::getNullValue(type(destination.type)), target);
                auto* payload = offset(target, layout.get(destination.type).offsets[1]);
                auto* status = resumeFrame(frame, payload, payload, true);
                auto* tag = type(*step.tag);
                auto* discriminant = ir.CreateSelect(ir.CreateICmpEQ(status, ir.getInt8(yielded)),
                    bits(tag, step.variants[0].tag), bits(tag, step.variants[1].tag));
                write(discriminant, target);
            }
            ir.CreateBr(blocks.at(e.edges.front()));
        }

        inline std::optional<std::size_t> inlineCallee(const Frontend::MIR::Exit& exit) const {
            if (!exit.inlineFrame || !exit.result || !exit.target) return {};
            const auto target = targets.find(key(*exit.target, exit.instance));
            if (target == targets.end() || !mir.functions[target->second].generatorReturn) return {};
            return target->second;
        }

        inline bool dependsOnFrame(std::size_t start, std::size_t ancestor) const {
            std::vector<std::size_t> work{start};
            std::set<std::size_t> seen;
            while (!work.empty()) {
                const auto callee = work.back();
                work.pop_back();
                if (callee == ancestor) return true;
                if (!seen.insert(callee).second) continue;
                for (const auto& block : mir.functions[callee].blocks)
                    if (const auto child = inlineCallee(*block.exit); child && generatorResidents[callee].contains(block.exit->result->local))
                        work.push_back(*child);
            }
            return false;
        }

        inline const FramePlan& framePlan(std::size_t index) {
            if (auto found = framePlans.find(index); found != framePlans.end()) return found->second;
            const auto& fn = mir.functions[index];
            FramePlan plan;
            const auto reserve = [&](std::uint64_t size, unsigned align) {
                plan.alignment = std::max(plan.alignment, align);
                auto alignmentPadding = (0 - plan.size) % align;
                if (alignmentPadding > UINT64_MAX - plan.size || size > UINT64_MAX - (plan.size + alignmentPadding))
                    fail("iterator frame exceeds the target address space");
                plan.size += alignmentPadding;
                const auto at = plan.size;
                plan.size += size;
                return at;
            };
            const auto& resident = generatorResidents[index];
            for (auto local : resident) {
                const auto& memory = layout.get(fn.locals[local].type);
                const auto slot = reserve(8, 8);
                plan.locals.emplace(local, std::pair{slot, reserve(memory.size, memory.alignment)});
            }
            for (const auto& block : fn.blocks) {
                for (const auto& op : block.instructions) if (resident.contains(op.place.local)) {
                    if (op.ifLive && needsDrop(op.place.type) && !plan.live.contains(op.place.local))
                        plan.live.emplace(op.place.local, reserve(1, 1));
                    if (op.inlineFrame && op.operation == "iterator")
                        plan.inlineFrames.emplace(op.place.local, reserve(builtinSize, 8));
                }
                if (const auto callee = inlineCallee(*block.exit); callee && resident.contains(block.exit->result->local)
                    && !dependsOnFrame(*callee, index)) {
                    const auto& inner = framePlan(*callee);
                    plan.inlineFrames.emplace(block.exit->result->local, reserve(inner.size, inner.alignment));
                }
            }
            return framePlans.emplace(index, std::move(plan)).first->second;
        }
    };
} // namespace AOO::Backend