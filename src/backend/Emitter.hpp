#pragma once

#include <charconv>
#include <tuple>

#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/Module.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

#include "CABI.hpp"
#include "layouts.hpp"

namespace AOO::Backend {
    struct Emitter {
    private:
        using V = llvm::Value;
        using T = llvm::Type;
        using ID = SemanticTypeID;
        using Ref = std::tuple<FileID, std::size_t, std::optional<std::size_t>>;
        const MIR::Program& mir;
        const TypeTable& types;
        const SourceManager& sources;
        llvm::Module& mod;
        llvm::IRBuilder<> ir;
        Layouts layout;
        CABI& cABI;
        std::map<ID, T*> representations;
        std::vector<llvm::Function*> functions;
        std::map<std::size_t, llvm::Function*> callbacks;
        std::map<ConstantFunction::Builtin, llvm::Function*> floatBitConversions;
        std::map<std::vector<ID>, llvm::Function*> captureDestructors;
        std::vector<std::size_t> pending;
        std::map<Ref, std::size_t> targets, lambdas;
        std::map<std::tuple<FileID, std::size_t, std::size_t>, llvm::GlobalVariable*> globals;
        std::map<std::pair<FileID, std::size_t>, std::size_t> constants;
        const MIR::Function* body{};
        llvm::Function* function{};
        llvm::Function* panicFunction{};
        std::vector<llvm::BasicBlock*> blocks;
        std::vector<V*> slots;
        std::map<MIR::LocalID, V*> liveFlags;
        std::map<MIR::LocalID, std::pair<bool, bool>> rangeEnds;
        std::size_t parameter = 0;
        std::size_t capture = 0;
        SourceRange site{};

        // All iterator frames have these fields first, including built-in iterators.
        static constexpr std::uint64_t resumeOffset = 0, destroyOffset = 8, stateOffset = 16, heapOffset = 20;
        static constexpr std::uint64_t frameHeaderSize = 24;
        static constexpr std::uint32_t running = UINT32_MAX, finished = UINT32_MAX - 1;
        static constexpr std::uint8_t alreadyFinished = 0, yielded = 1, returned = 2;

        struct GeneratorEntries {
            llvm::Function* initialize;
            llvm::Function* resume;
            llvm::Function* destroy;
        };
        struct FramePlan {
            std::uint64_t size = frameHeaderSize;
            unsigned alignment = 8;
            std::map<MIR::LocalID, std::pair<std::uint64_t, std::uint64_t>> locals;
            std::map<MIR::LocalID, std::uint64_t> live;
            std::map<MIR::LocalID, std::uint64_t> inlineFrames;
        };
        std::map<std::size_t, GeneratorEntries> generators;
        std::map<std::size_t, FramePlan> framePlans;
        std::map<ID, llvm::Function*> builtinResumes;
        std::map<MIR::LocalID, ID> inlineBuiltins;
        std::vector<std::set<MIR::LocalID>> generatorResidents;
        llvm::Function* builtinDestroy{};
        std::size_t bodyIndex{};
        V* generatorFrame{};

        [[noreturn]] inline void fail(std::string message) const {
            const auto& f = sources.file(site.file);
            auto loc = f.location(site.begin);
            throw std::runtime_error(std::string(f.path()) + ":" + std::to_string(loc.line) + ":" + std::to_string(loc.column) + ": " + message);
        }
        static inline Ref key(DeclarationRef ref, std::optional<std::size_t> instance = {}) { return {ref.file, ref.declaration.index, instance}; }
        inline const SemanticType& shape(ID id) const { return types[types.valueType(id)]; }
        inline bool signedType(ID id) const { return shape(id).name.starts_with("i") || shape(id).name == "untyped integer"; }
        static inline std::uint64_t number(std::string_view s) {
            std::uint64_t n{};
            auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), n);
            if (error != std::errc{} || end != s.data() + s.size()) throw std::runtime_error("invalid MIR integer: " + std::string(s));
            return n;
        }
        inline T* bytes(std::uint64_t n) { return llvm::ArrayType::get(ir.getInt8Ty(), n); }
        inline T* type(ID id) {
            id = types.valueType(id);
            if (auto it = representations.find(id); it != representations.end()) return it->second;
            const auto& t = types[id];
            T* result{};
            if (t.form == TypeForm::TraitImplementation) result = ir.getInt1Ty();
            else if (t.form == TypeForm::Primitive) {
                if (t.name == "bool") result = ir.getInt1Ty();
                else if (t.name == "f32") result = ir.getFloatTy();
                else if (t.name == "f64") result = ir.getDoubleTy();
                else if (auto w = TypeTable::width(t.name)) result = ir.getIntNTy(w);
                else if (t.name == "void" || t.name == "^") result = bytes(0);
            }
            else if (t.form == TypeForm::Literal) result = t.name.find("float") != std::string::npos ? ir.getDoubleTy() : ir.getInt64Ty();
            else if (types.pointedTrait(id) != TypeTable::deferred) result = llvm::StructType::get(ir.getPtrTy(), ir.getPtrTy());
            else if (t.form == TypeForm::Pointer || t.form == TypeForm::Nullable || (t.form == TypeForm::Closure && t.captures.empty())) result = ir.getPtrTy();
            else if (t.form == TypeForm::Slice) result = llvm::StructType::get(ir.getPtrTy(), ir.getInt64Ty());
            else if (t.form == TypeForm::Function) result = llvm::StructType::get(ir.getPtrTy(), ir.getPtrTy());
            else if (t.form == TypeForm::Iterator) result = ir.getPtrTy();
            else if (t.form == TypeForm::Range || t.form == TypeForm::InclusiveRange) result = llvm::StructType::get(type(t.parts.front()), type(t.parts.front()));
            else if (t.form == TypeForm::Array && t.length)
                result = *t.length ? llvm::ArrayType::get(type(t.parts.front()), *t.length) : bytes(0);
            else if (t.form == TypeForm::Nominal || t.form == TypeForm::Closure) {
                const auto& spec = layout.get(id);
                std::vector<T*> members;
                std::uint64_t offset = 0;
                auto place = [&](T* field, std::uint64_t at, std::uint64_t size) {
                    if (offset < at) members.push_back(bytes(at - offset));
                    members.push_back(field);
                    offset = at + size;
                };
                if (t.form == TypeForm::Closure) {
                    place(ir.getPtrTy(), 0, 8);
                    for (std::size_t i = 0; i < t.captures.size(); ++i)
                        place(type(t.captures[i]), spec.offsets[i + 1], layout.get(t.captures[i]).size);
                }
                else if (const auto& rec = mir.records.at(id); rec.tag) {
                    place(type(*rec.tag), 0, layout.get(*rec.tag).size);
                    place(bytes(spec.size - spec.offsets[1]), spec.offsets[1], spec.size - spec.offsets[1]);
                }
                else
                    for (std::size_t i = 0; i < rec.fields.size(); ++i)
                        place(type(rec.fields[i].type), spec.offsets[i], layout.get(rec.fields[i].type).size);
                if (offset < spec.size) members.push_back(bytes(spec.size - offset));
                result = llvm::StructType::create(mod.getContext(), members, "aoo." + std::to_string(id.index) + "." + t.name, true);
            }
            if (!result) fail("unsupported type in native code: " + types.spelling(id));
            if (mod.getDataLayout().getTypeAllocSize(result) != layout.get(id).size) fail("native representation disagrees with the AOO layout of " + types.spelling(id));
            representations.emplace(id, result);
            return result;
        }
        inline bool unit(ID id) const { return shape(id).name == "void" || shape(id).name == "^"; }
        inline llvm::FunctionType* signature(ID result, std::size_t count) {
            return llvm::FunctionType::get(unit(result) ? ir.getVoidTy() : type(result), std::vector<T*>(count, ir.getPtrTy()), false);
        }
        inline void saveProcessArgument(llvm::IRBuilder<>& builder, V* arg, const char* name) {
            auto* global = new llvm::GlobalVariable(
                mod,
                arg->getType(),
                false,
                llvm::GlobalValue::InternalLinkage,
                llvm::Constant::getNullValue(arg->getType()),
                name
            );
            builder.CreateStore(arg, global);
        }
        // MIR bodies receive addresses. A closure passed across the C boundary
        // has one stable entry point with the target's native calling convention.
        inline llvm::Function* closureAddress(std::size_t index) {
            const auto& fn = mir.functions[index];
            auto* impl = reference(index);
            if (!shape(fn.signature).captures.empty()) return impl;
            if (auto it = callbacks.find(index); it != callbacks.end()) return it->second;
            if (!mir.cClosures.contains(fn.signature)) {
                const auto count = impl->arg_size();
                auto* wrapper = llvm::Function::Create(signature(fn.result, count + 1),
                    llvm::GlobalValue::InternalLinkage, (impl->getName() + ".closure").str(), mod);
                llvm::IRBuilder<> bridge(llvm::BasicBlock::Create(mod.getContext(), "entry", wrapper));
                std::vector<V*> args;
                for (std::size_t i = 0; i < count; ++i) args.push_back(wrapper->getArg(i + 1));
                auto* returned = bridge.CreateCall(impl, args);
                if (shape(fn.result).name == "^") bridge.CreateUnreachable();
                else if (unit(fn.result)) bridge.CreateRetVoid();
                else bridge.CreateRet(returned);
                callbacks.emplace(index, wrapper);
                return wrapper;
            }
            const auto& abi = cABI.signature(fn.signature);
            auto* wrapper = llvm::Function::Create(
                abi.type,
                fn.cExport ? llvm::GlobalValue::ExternalLinkage : llvm::GlobalValue::InternalLinkage,
                fn.cExport ? fn.name : (impl->getName() + ".callback").str(),
                mod
            );
            wrapper->setAttributes(abi.attributes);
            llvm::IRBuilder<> bridge(llvm::BasicBlock::Create(mod.getContext(), "entry", wrapper));
            if (fn.entry && fn.cExport) {
                // C code can call this main(void) with no arguments. Read the same
                // process arguments from the UCRT as on the usual main(argc, argv) path.
                auto access = llvm::FunctionType::get(bridge.getPtrTy(), false);
                auto argc = bridge.CreateCall(mod.getOrInsertFunction("__p___argc", access));
                auto argv = bridge.CreateCall(mod.getOrInsertFunction("__p___argv", access));
                saveProcessArgument(bridge, bridge.CreateLoad(bridge.getInt32Ty(), argc), "aoo.argc");
                saveProcessArgument(bridge, bridge.CreateLoad(bridge.getPtrTy(), argv), "aoo.argv");
            }
            unsigned next = abi.result.indirect;
            std::vector<V*> args;
            for (const auto& arg : abi.arguments) {
                if (arg.indirect) args.push_back(wrapper->getArg(next++));
                else {
                    auto* slot = bridge.CreateAlloca(arg.memory);
                    if (arg.direct) bridge.CreateAlignedStore(wrapper->getArg(next++), slot, llvm::Align(1));
                    args.push_back(slot);
                }
            }
            auto* value = bridge.CreateCall(impl, args);
            if (shape(fn.result).name == "^") bridge.CreateUnreachable();
            else if (abi.result.direct) {
                auto* storage = bridge.CreateAlloca(type(fn.result));
                bridge.CreateAlignedStore(value, storage, llvm::Align(1));
                bridge.CreateRet(bridge.CreateAlignedLoad(abi.result.direct, storage, llvm::Align(1)));
            }
            else {
                if (abi.result.indirect) bridge.CreateAlignedStore(value, wrapper->getArg(0), llvm::Align(1));
                bridge.CreateRetVoid();
            }
            callbacks.emplace(index, wrapper);
            return wrapper;
        }

        inline void callClosure(ID sig, V* target, const std::vector<V*>& addresses, V* destination) {
            const auto& abi = cABI.signature(sig);
            std::vector<V*> args;
            llvm::IRBuilder<> entry(function->getEntryBlock().begin());
            llvm::AllocaInst* returned{};
            if (abi.result.indirect) {
                returned = entry.CreateAlloca(abi.result.memory);
                returned->setAlignment(llvm::Align(16));
                args.push_back(returned);
            }
            for (std::size_t i = 0; i < abi.arguments.size(); ++i) {
                const auto& arg = abi.arguments[i];
                if (arg.indirect) {
                    auto* copy = entry.CreateAlloca(arg.memory);
                    copy->setAlignment(llvm::Align(16));
                    write(read(arg.memory, addresses[i]), copy);
                    args.push_back(copy);
                }
                else if (arg.direct) args.push_back(read(arg.direct, addresses[i]));
            }
            auto* call = ir.CreateCall(abi.type, target, args);
            call->setAttributes(abi.attributes);
            if (returned) write(read(abi.result.memory, returned), destination);
            else if (abi.result.direct) write(call, destination);
        }
        inline V* read(T* t, V* addr) { return ir.CreateAlignedLoad(t, addr, llvm::Align(1)); }
        inline void write(V* v, V* addr) { ir.CreateAlignedStore(v, addr, llvm::Align(1)); }
        inline V* offset(V* addr, std::uint64_t n) { return n ? ir.CreateConstGEP1_64(ir.getInt8Ty(), addr, n) : addr; }
        inline V* slot(std::size_t n) { return ir.CreateLoad(ir.getPtrTy(), slots.at(n)); }
        inline V* element(V* addr, ID typeID, V* index) { return ir.CreateGEP(type(typeID), addr, index); }
        inline std::size_t fieldIndex(ID id, std::string_view name) {
            const auto& fields = mir.records.at(types.valueType(id)).fields;
            auto f = std::ranges::find(fields, name, &MIR::Field::name);
            if (f == fields.end()) fail("unknown MIR field " + std::string(name));
            return f - fields.begin();
        }
        inline V* address(const MIR::Place& p) {
            auto addr = slot(p.local);
            auto id = body->locals[p.local].type;
            V* table = nullptr;
            for (const auto& part : p.path) {
                const auto& t = shape(id);
                if (part.kind == MIR::ProjectionKind::Field) {
                    if (part.dispatchSlot) {
                        auto field = read(ir.getInt64Ty(), offset(table, *part.dispatchSlot * 8));
                        addr = ir.CreateGEP(ir.getInt8Ty(), addr, field);
                        id = part.type;
                        continue;
                    }
                    const auto idx = t.form == TypeForm::Range || t.form == TypeForm::InclusiveRange ? std::size_t(part.member == "end") : fieldIndex(id, part.member);
                    addr = offset(addr, layout.get(id).offsets.at(idx));
                }
                else if (part.kind == MIR::ProjectionKind::Payload) addr = offset(addr, layout.get(id).offsets.at(1));
                else if (part.kind == MIR::ProjectionKind::Dereference) {
                    if (types.pointedTrait(id) != TypeTable::deferred) table = read(ir.getPtrTy(), offset(addr, 8));
                    addr = read(ir.getPtrTy(), addr);
                }
                else {
                    const auto indexType = part.index ? body->locals.at(*part.index).type : ID{};
                    auto idx = part.index ?
                        ir.CreateIntCast(read(type(indexType), slot(*part.index)), ir.getInt64Ty(), signedType(indexType))
                        : static_cast<V*>(ir.getInt64(part.constantIndex.value()));
                    addr = element(addr, part.type, idx);
                }
                id = part.type;
            }
            return addr;
        }
        inline V* load(const MIR::Place& p) { return read(type(p.type), address(p)); }
        inline V* truth(V* v) {
            if (v->getType()->isIntegerTy(1)) return v;
            if (v->getType()->isPointerTy() || v->getType()->isIntegerTy()) return ir.CreateIsNotNull(v);
            if (v->getType()->isStructTy()) return ir.CreateIsNotNull(ir.CreateExtractValue(v, 0));
            fail("unsupported condition type");
        }
        std::map<std::pair<ID, ID>, llvm::GlobalVariable*> tables;
        inline llvm::GlobalVariable* dispatchTable(ID owner, ID trait) {
            const auto identity = std::pair{owner, trait};
            if (auto it = tables.find(identity); it != tables.end()) return it->second;
            const auto& dispatch = mir.dispatchTables.at(identity);
            std::vector<llvm::Constant*> entries;
            for (const auto& name : dispatch.fields)
                entries.push_back(ir.getInt64(layout.get(owner).offsets.at(fieldIndex(owner, name))));
            for (const auto& method : dispatch.methods)
                entries.push_back(reference(targets.at(key(method.declaration, method.instance))));
            // Table identity is observable, even for two empty implementations.
            if (entries.empty()) entries.push_back(ir.getInt64(0));
            auto* data = llvm::ConstantStruct::getAnon(mod.getContext(), entries);
            auto* global = new llvm::GlobalVariable(mod, data->getType(), true, llvm::GlobalValue::PrivateLinkage, data, "trait.table");
            tables.emplace(identity, global);
            return global;
        }

        inline V* cast(V* v, ID from, ID to) {
            auto a = v->getType(), b = type(to);
            if (a == b) return v;
            if (types.pointedTrait(from) != TypeTable::deferred) {
                auto* address = ir.CreateExtractValue(v, 0);
                return b->isIntegerTy() ? ir.CreatePtrToInt(address, b) : address;
            }
            if (const auto trait = types.pointedTrait(to); trait != TypeTable::deferred) {
                const auto pointer = types.withoutOuterAttributes(from);
                const auto owner = types.valueType(types[pointer].parts.front());
                auto* pair = ir.CreateInsertValue(llvm::Constant::getNullValue(b), v, 0);
                auto* result = ir.CreateInsertValue(pair, dispatchTable(owner, trait), 1);
                return ir.CreateSelect(ir.CreateIsNull(v), llvm::Constant::getNullValue(b), result);
            }
            if (shape(from).form == TypeForm::Closure && shape(to).form == TypeForm::Function) {
                return functionValue(v, from, b);
            }
            if (a->isIntegerTy() && b->isIntegerTy()) return ir.CreateIntCast(v, b, signedType(from));
            if (a->isFloatingPointTy() && b->isFloatingPointTy()) return ir.CreateFPCast(v, b);
            if (a->isIntegerTy() && b->isFloatingPointTy()) return signedType(from) ? ir.CreateSIToFP(v, b) : ir.CreateUIToFP(v, b);
            if (a->isFloatingPointTy() && b->isIntegerTy()) return signedType(to) ? ir.CreateFPToSI(v, b) : ir.CreateFPToUI(v, b);
            if (a->isPointerTy() && b->isIntegerTy()) return ir.CreatePtrToInt(v, b);
            if (a->isIntegerTy() && b->isPointerTy()) return ir.CreateIntToPtr(v, b);
            fail("unsupported conversion from " + types.spelling(from) + " to " + types.spelling(to));
        }
        inline const MIR::VariantLayout& variant(ID id, DeclarationRef ref) {
            const auto& vs = mir.records.at(types.valueType(id)).variants;
            auto it = std::ranges::find(vs, ref, &MIR::VariantLayout::declaration);
            if (it == vs.end()) fail("missing variant identity");
            return *it;
        }
        inline V* length(const MIR::Place& p) {
            auto& t = shape(p.type);
            if (t.form == TypeForm::Array && t.length) return ir.getInt64(*t.length);
            if (t.form == TypeForm::Slice) return ir.CreateExtractValue(load(p), 1);
            fail("missing container length");
        }
        inline V* data(const MIR::Place& p) {
            auto& t = shape(p.type);
            if (t.form == TypeForm::Array) return address(p);
            if (t.form == TypeForm::Slice) return ir.CreateExtractValue(load(p), 0);
            if (t.form == TypeForm::Pointer) return load(p);
            fail("missing container address");
        }
        inline std::pair<V*, V*> bounds(const MIR::Place& range, const MIR::Place& container) {
            auto v = load(range);
            auto [openStart, openEnd] = rangeEnds[range.local];
            bool sign = signedType(shape(range.type).parts.front());
            V* start = openStart ? static_cast<V*>(ir.getInt64(0)) : ir.CreateIntCast(ir.CreateExtractValue(v, 0), ir.getInt64Ty(), sign);
            V* end = openEnd ? length(container) : ir.CreateIntCast(ir.CreateExtractValue(v, 1), ir.getInt64Ty(), sign);
            return {start, end};
        }
        inline llvm::Function* panic() {
            if (panicFunction) return panicFunction;
            llvm::IRBuilderBase::InsertPointGuard guard(ir);
            auto sig = llvm::FunctionType::get(ir.getVoidTy(), {ir.getPtrTy()}, false);
            panicFunction = llvm::Function::Create(sig, llvm::GlobalValue::InternalLinkage, "aoo.panic", mod);
            panicFunction->addFnAttr(llvm::Attribute::NoReturn);
            ir.SetInsertPoint(llvm::BasicBlock::Create(mod.getContext(), "entry", panicFunction));
            auto stderrFn = mod.getOrInsertFunction("__acrt_iob_func", llvm::FunctionType::get(ir.getPtrTy(), {ir.getInt32Ty()}, false));
            auto puts = mod.getOrInsertFunction("fputs", llvm::FunctionType::get(ir.getInt32Ty(), {ir.getPtrTy(), ir.getPtrTy()}, false));
            auto stream = ir.CreateCall(stderrFn, {ir.getInt32(2)});
            ir.CreateCall(puts, {panicFunction->getArg(0), stream});
            auto flush = mod.getOrInsertFunction("fflush", llvm::FunctionType::get(ir.getInt32Ty(), {ir.getPtrTy()}, false));
            ir.CreateCall(flush, {stream});
            auto behavior = mod.getOrInsertFunction("_set_abort_behavior", llvm::FunctionType::get(ir.getInt32Ty(), {ir.getInt32Ty(), ir.getInt32Ty()}, false));
            ir.CreateCall(behavior, {ir.getInt32(0), ir.getInt32(3)});
            ir.CreateCall(mod.getOrInsertFunction("abort", llvm::FunctionType::get(ir.getVoidTy(), false)));
            ir.CreateUnreachable();
            return panicFunction;
        }
        inline void abortAt(std::string reason) {
            auto& src = sources.file(site.file);
            auto loc = src.location(site.begin);
            auto msg = "panic: " + reason + "\nat " + std::string(src.path()) + ":" + std::to_string(loc.line) + ":" + std::to_string(loc.column) + "\n";
            ir.CreateCall(panic(), {ir.CreateGlobalString(msg)});
            ir.CreateUnreachable();
        }
        // Compare typed values. Padding and inactive payload bytes never participate.
        inline V* equal(ID id, V* left, V* right) {
            const auto& t = shape(id);
            auto repr = type(id);
            if (unit(id)) return ir.getTrue();
            if (repr->isIntegerTy() || repr->isPointerTy()) return ir.CreateICmpEQ(read(repr, left), read(repr, right));
            if (repr->isFloatingPointTy()) return ir.CreateFCmpOEQ(read(repr, left), read(repr, right));
            if (t.form == TypeForm::Function || types.pointedTrait(id) != TypeTable::deferred) {
                auto a = read(repr, left), b = read(repr, right);
                return ir.CreateAnd(
                    ir.CreateICmpEQ(ir.CreateExtractValue(a, 0), ir.CreateExtractValue(b, 0)),
                    ir.CreateICmpEQ(ir.CreateExtractValue(a, 1), ir.CreateExtractValue(b, 1))
                );
            }

            auto start = ir.GetInsertBlock();
            auto done = block("equal.done");
            auto result = llvm::PHINode::Create(ir.getInt1Ty(), 2, "equal", done);
            if (t.form == TypeForm::Array) {
                auto head = block("equal.element"), body = block("equal.compare");
                ir.CreateBr(head);
                ir.SetInsertPoint(head);
                auto i = ir.CreatePHI(ir.getInt64Ty(), 2);
                i->addIncoming(ir.getInt64(0), start);
                ir.CreateCondBr(ir.CreateICmpEQ(i, ir.getInt64(*t.length)), done, body);
                result->addIncoming(ir.getTrue(), head);
                ir.SetInsertPoint(body);
                auto item = t.parts.front();
                auto same = equal(item, element(left, item, i), element(right, item, i));
                i->addIncoming(ir.CreateAdd(i, ir.getInt64(1)), ir.GetInsertBlock());
                result->addIncoming(ir.getFalse(), ir.GetInsertBlock());
                ir.CreateCondBr(same, head, done);
            }
            else if (t.form == TypeForm::Nominal) {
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
                    if (variant.payload != TypeTable::deferred) {
                        auto test = block("equal.payload");
                        sw->addCase(llvm::ConstantInt::get(llvm::cast<llvm::IntegerType>(tagType), variant.tag), test);
                        ir.SetInsertPoint(test);
                        auto same = equal(variant.payload, offset(left, payload), offset(right, payload));
                        result->addIncoming(same, ir.GetInsertBlock());
                        ir.CreateBr(done);
                    }
            }
            else fail("unsupported equality for " + types.spelling(id));
            ir.SetInsertPoint(done);
            return result;
        }
        inline V* operation(std::string_view op, ID dst, const std::vector<MIR::Operand>& in) {
            if (in.empty()) fail("missing operand for " + std::string(op));
            ID leftID = in[0].place.type;
            if ((op == "==" || op == "!=") && type(leftID)->isAggregateType()) {
                auto same = shape(leftID).form == TypeForm::Array && shape(leftID).length != shape(in[1].place.type).length ?
                    static_cast<V*>(ir.getFalse())
                    : equal(leftID, address(in[0].place), address(in[1].place));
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
            if (op == "!" && types.pointedTrait(leftID) != TypeTable::deferred) return ir.CreateNot(truth(a));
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
        inline V* check(const MIR::Exit& e) {
            const auto& p = e.inputs[0].place;
            const auto& op = e.operation;
            if (op == "index-bounds") return ir.CreateICmpULT(ir.CreateIntCast(load(e.inputs[1].place), ir.getInt64Ty(), signedType(e.inputs[1].place.type)), length(p));
            if (op == "slice-bounds") {
                const auto& r = e.inputs[1].place;
                auto [a, b] = bounds(r, p);
                if (shape(r.type).form == TypeForm::InclusiveRange && !rangeEnds[r.local].second)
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
        inline V* bits(T* t, std::uint64_t raw) {
            if (!raw && t->isStructTy()) return llvm::Constant::getNullValue(t);
            if (t->isPointerTy()) return llvm::ConstantExpr::getIntToPtr(ir.getInt64(raw), t);
            if (t->isFloatingPointTy()) return llvm::ConstantExpr::getBitCast(llvm::ConstantInt::get(ir.getIntNTy(t->getPrimitiveSizeInBits().getFixedValue()), raw), t);
            if (!t->isIntegerTy()) fail("invalid scalar constant");
            return llvm::ConstantInt::get(t, raw);
        }
        // COFF fixes a DLL data address through its import table when the image
        // is loaded. Leave ordinary relocations and all other fields static.
        llvm::Function* importStartup{};

        inline llvm::Constant* resolveImport(llvm::Constant* initial, V* destination) {
            auto* type = initial->getType();
            if (type->isPointerTy()) {
                auto* base = llvm::dyn_cast<llvm::GlobalVariable>(llvm::getUnderlyingObject(initial));
                if (!base || !base->hasDLLImportStorageClass()) return initial;
                if (!importStartup) {
                    auto* sig = llvm::FunctionType::get(ir.getVoidTy(), false);
                    importStartup = llvm::Function::Create(sig, llvm::GlobalValue::InternalLinkage, "aoo.resolve.imports", mod);
                    auto* entry = llvm::BasicBlock::Create(mod.getContext(), "entry", importStartup);
                    llvm::ReturnInst::Create(mod.getContext(), entry);
                    llvm::appendToGlobalCtors(mod, importStartup, 0);
                }
                llvm::IRBuilder<> startup(importStartup->getEntryBlock().getTerminator());
                startup.CreateAlignedStore(initial, destination, llvm::Align(1));
                return llvm::Constant::getNullValue(type);
            }
            if (!llvm::isa<llvm::ConstantAggregate>(initial) || !initial->isDLLImportDependent()) return initial;
            std::vector<llvm::Constant*> fields;
            bool changed = false;
            const auto count = initial->getNumOperands();
            for (unsigned i = 0; i < count; ++i) {
                auto* child = llvm::cast<llvm::Constant>(initial->getOperand(i));
                auto* at = ir.CreateConstGEP2_32(type, destination, 0, i);
                // Repeated AOO array elements are stored as pairs of identical
                // subarrays. Resolve one half and copy it, preserving compact IR.
                if (i == 1 && count == 2 && type->isArrayTy() && child == initial->getOperand(0)) {
                    fields.push_back(fields.front());
                    if (changed) {
                        llvm::IRBuilder<> startup(importStartup->getEntryBlock().getTerminator());
                        startup.CreateMemCpy(at, llvm::Align(1), destination, llvm::Align(1), mod.getDataLayout().getTypeAllocSize(child->getType()));
                    }
                } else {
                    auto* field = resolveImport(child, at);
                    fields.push_back(field);
                    changed |= field != child;
                }
            }
            if (!changed) return initial;
            if (auto* array = llvm::dyn_cast<llvm::ArrayType>(type)) return llvm::ConstantArray::get(array, fields);
            return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(type), fields);
        }

        inline llvm::GlobalVariable* globalStorage(const ConstantTarget& key, ID id) {
            if (auto it = globals.find(key); it != globals.end()) return it->second;
            const auto init = mir.globalInitializers.find(key);
            if (init == mir.globalInitializers.end()) fail("global initializer requires compile-time evaluation");
            auto* storage = new llvm::GlobalVariable(mod, type(id), false, llvm::GlobalValue::InternalLinkage, nullptr, "aoo.global");
            globals.emplace(key, storage);
            storage->setAlignment(llvm::Align(layout.get(id).alignment));
            storage->replaceInitializer(resolveImport(constantStorage(init->second), storage));
            return storage;
        }

        inline llvm::Function* floatBitConversion(ConstantFunction::Builtin builtin, ID id) {
            if (const auto it = floatBitConversions.find(builtin); it != floatBitConversions.end()) return it->second;
            if (shape(id).form == TypeForm::Nullable) id = shape(id).parts.front();
            const auto& callable = shape(id);
            const auto result = callable.parts.front();
            const auto input = callable.parts.back();
            auto closure = callable;
            closure.form = TypeForm::Closure;
            const auto normal = types.ids.find(closure);
            const bool c = normal != types.ids.end() && mir.cClosures.contains(normal->second);
            const auto* abi = c ? &cABI.signature(normal->second) : nullptr;
            auto* function = llvm::Function::Create(abi ? abi->type : signature(result, 2), llvm::GlobalValue::InternalLinkage,
                "aoo.float.bits." + std::to_string(static_cast<unsigned>(builtin)), mod);
            if (abi) function->setAttributes(abi->attributes);
            llvm::IRBuilder<> bridge(llvm::BasicBlock::Create(mod.getContext(), "entry", function));
            auto* bits = abi ? static_cast<V*>(function->getArg(0)) : bridge.CreateAlignedLoad(type(input), function->getArg(1), llvm::Align(1));
            bridge.CreateRet(bridge.CreateBitCast(bits, type(result)));
            floatBitConversions.emplace(builtin, function);
            return function;
        }

        inline llvm::Constant* constantStorage(ID valueID) {
            const auto& value = types[valueID];
            const auto id = value.parts.front();
            const auto& t = shape(id);
            if (unit(id)) return llvm::Constant::getNullValue(type(id));
            if (value.bits) return llvm::cast<llvm::Constant>(bits(type(id), *value.bits));
            if (value.function) {
                const auto& fn = *value.function;
                const DeclarationRef ref{fn.file, DeclID{fn.index}};
                llvm::Constant* address;
                if (fn.builtin != ConstantFunction::Builtin::None) address = floatBitConversion(fn.builtin, id);
                else if (fn.lambda) address = closureAddress(lambdas.at({fn.file, fn.index, fn.instance}));
                else if (cABI.hasFunction(ref)) address = cABI.functionAddress(ref);
                else address = closureAddress(targets.at(key(ref, fn.instance)));
                if (t.form == TypeForm::Function) return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(type(id)), {address, llvm::ConstantPointerNull::get(ir.getPtrTy())});
                return address;
            }
            if (value.address) {
                auto owner = value.address->storage;
                const auto [file, declaration, slot] = value.address->global;
                const DeclarationRef ref{file, DeclID{declaration}, slot};
                auto* base = cABI.hasGlobal(ref) ? cABI.globalAddress(ref) : globalStorage(value.address->global, owner);
                std::uint64_t displacement = 0;
                for (auto index : value.address->path) {
                    if (shape(owner).form == TypeForm::Array) {
                        owner = shape(owner).parts.front();
                        displacement += index * layout.get(owner).size;
                    } else {
                        displacement += layout.get(owner).offsets.at(index);
                        owner = mir.records.at(types.valueType(owner)).fields.at(index).type;
                    }
                }
                return llvm::ConstantExpr::getPtrAdd(base, ir.getInt64(displacement));
            }

            if (t.form == TypeForm::Range || t.form == TypeForm::InclusiveRange)
                return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(type(id)), {constantStorage(value.elements.at(0)), constantStorage(value.elements.at(1))});
            std::vector<llvm::Constant*> parts;
            if (t.form == TypeForm::Array || t.form == TypeForm::Slice) {
                std::uint64_t start = 0;
                for (const auto& [end, item] : value.elements.runs) {
                    auto* block = constantStorage(item);
                    auto n = end - start;
                    if (block->isNullValue()) parts.push_back(llvm::ConstantAggregateZero::get(llvm::ArrayType::get(block->getType(), n)));
                    else {
                        // Reuse pairs of identical blocks without expanding a repeated initializer in memory.
                        for (; n; n >>= 1) {
                            if (n & 1) parts.push_back(block);
                            if (n > 1) block = llvm::ConstantArray::get(llvm::ArrayType::get(block->getType(), 2), {block, block});
                        }
                    }
                    start = end;
                }
                auto* data = llvm::ConstantStruct::getAnon(mod.getContext(), parts, true);
                if (t.form == TypeForm::Array) return data;
                auto* literal = new llvm::GlobalVariable(mod, data->getType(), true, llvm::GlobalValue::PrivateLinkage, data, "literal");
                literal->setAlignment(llvm::Align(layout.get(t.parts.front()).alignment));
                return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(type(id)), {literal, ir.getInt64(start)});
            }

            const auto& spec = layout.get(id);
            const auto& rec = mir.records.at(id);
            std::uint64_t position = 0;
            const auto pad = [&](std::uint64_t end) {
                if (position < end) parts.push_back(llvm::ConstantAggregateZero::get(bytes(end - position)));
                position = end;
            };
            if (value.variant) {
                const auto [file, decl, slot] = *value.variant;
                const auto& selected = variant(id, {file, DeclID{decl}, slot});
                if (!unit(*rec.tag)) {
                    parts.push_back(llvm::ConstantInt::get(type(*rec.tag), selected.tag));
                    position = layout.get(*rec.tag).size;
                }
                if (value.elements.size()) {
                    pad(spec.offsets.at(1));
                    parts.push_back(constantStorage(value.elements.at(0)));
                    position += layout.get(selected.payload).size;
                }
            } else {
                for (std::size_t i = 0; i < rec.fields.size(); ++i) {
                    pad(spec.offsets.at(i));
                    parts.push_back(constantStorage(value.elements.at(i)));
                    position += layout.get(rec.fields[i].type).size;
                }
            }
            pad(spec.size);
            return llvm::ConstantStruct::getAnon(mod.getContext(), parts, true);
        }

        inline void aggregate(const MIR::Instruction& ins) {
            auto id = ins.place.type;
            auto dst = address(ins.place);
            write(llvm::Constant::getNullValue(type(id)), dst);
            const auto& t = shape(id);
            std::string_view spec = ins.operation;
            spec.remove_prefix(std::string_view("aggregate").size());
            std::uint64_t position = 0;
            for (std::size_t i = 0; i < ins.inputs.size(); ++i) {
                if (!spec.starts_with('.')) fail("missing aggregate field");
                spec.remove_prefix(1);
                auto next = spec.find('.');
                auto label = spec.substr(0, next);
                spec = next == spec.npos ? std::string_view{} : spec.substr(next);
                const auto& p = ins.inputs[i].place;
                if (label.starts_with("spread-")) {
                    auto span = label.substr(7);
                    auto dash = span.find('-');
                    auto start = number(span.substr(0, dash)), end = number(span.substr(dash + 1));
                    auto size = layout.get(t.parts.front()).size;
                    ir.CreateMemCpy(offset(dst, start * size), llvm::MaybeAlign(1), offset(address(p), start * size), llvm::MaybeAlign(1), (end - start) * size);
                    position = end;
                    continue;
                }
                const bool repeated = label.ends_with("-repeat");
                if (repeated) label.remove_suffix(7);
                auto v = load(p);
                V* first{};
                if (t.form == TypeForm::Array) first = element(dst, t.parts.front(), ir.getInt64(position));
                else {
                    if (label != "item") position = fieldIndex(id, label);
                    first = offset(dst, layout.get(id).offsets.at(position));
                }
                if (repeated) {
                    ++i;
                    // The type checker records the compile-time count on the instruction.
                    if (!ins.repeatCounts.contains(i)) fail("missing initializer repeat count");
                    auto times = ins.repeatCounts.at(i);
                    if (!times) continue;
                    auto prev = ir.GetInsertBlock();
                    auto loop = llvm::BasicBlock::Create(mod.getContext(), "repeat", function);
                    auto done = llvm::BasicBlock::Create(mod.getContext(), "repeat.done", function);
                    ir.CreateBr(loop);
                    ir.SetInsertPoint(loop);
                    auto counter = ir.CreatePHI(ir.getInt64Ty(), 2);
                    counter->addIncoming(ir.getInt64(0), prev);
                    write(v, element(first, p.type, counter));
                    auto following = ir.CreateAdd(counter, ir.getInt64(1));
                    counter->addIncoming(following, loop);
                    ir.CreateCondBr(ir.CreateICmpULT(following, ir.getInt64(times)), loop, done);
                    ir.SetInsertPoint(done);
                    position += times;
                }
                else {
                    write(v, first);
                    ++position;
                }
            }
        }
        inline void propagate(const MIR::Place& src, const MIR::Place& dst) {
            if (types.valueType(src.type) == types.valueType(dst.type)) {
                write(load(src), address(dst));
                return;
            }
            const auto& from = mir.records.at(types.valueType(src.type));
            const auto& to = mir.records.at(types.valueType(dst.type));
            auto input = address(src), output = address(dst);
            auto tag = read(type(from.tag.value()), input);
            auto invalid = llvm::BasicBlock::Create(mod.getContext(), "propagate.invalid", function);
            auto done = llvm::BasicBlock::Create(mod.getContext(), "propagate.done", function);
            auto select = ir.CreateSwitch(tag, invalid);
            ir.SetInsertPoint(invalid);
            ir.CreateUnreachable();
            for (const auto& variant : from.variants)
                if (variant.failure) {
                    auto target = std::ranges::find(to.variants, variant.name, &MIR::VariantLayout::name);
                    if (target == to.variants.end() || !target->failure) fail("missing failure variant " + variant.name);
                    auto block = llvm::BasicBlock::Create(mod.getContext(), "propagate." + variant.name, function);
                    select->addCase(llvm::ConstantInt::get(llvm::cast<llvm::IntegerType>(tag->getType()), variant.tag), block);
                    ir.SetInsertPoint(block);
                    write(llvm::Constant::getNullValue(type(dst.type)), output);
                    write(bits(type(to.tag.value()), target->tag), output);
                    if (variant.payload != TypeTable::deferred) {
                        auto payload = read(type(variant.payload), offset(input, layout.get(src.type).offsets[1]));
                        write(cast(payload, variant.payload, target->payload), offset(output, layout.get(dst.type).offsets[1]));
                    }
                    ir.CreateBr(done);
                }
            ir.SetInsertPoint(done);
        }
        inline llvm::BasicBlock* block(const char* name) { return llvm::BasicBlock::Create(mod.getContext(), name, function); }
        using DropParts = decltype(MIR::Instruction::destructionParts);
        inline bool needsDrop(ID id) const {
            if (shape(id).form == TypeForm::Function || shape(id).form == TypeForm::Iterator) return true;
            if (shape(id).form == TypeForm::Array) return shape(id).length != 0 && needsDrop(shape(id).parts.front());
            if (shape(id).form == TypeForm::Closure) return std::ranges::any_of(shape(id).captures, [&](ID capture) { return needsDrop(capture); });
            auto it = mir.records.find(types.valueType(id));
            if (it == mir.records.end()) return false;
            const auto& r = it->second;
            return r.destructor
                || std::ranges::any_of(r.fields, [&](const auto& f) { return needsDrop(f.type); })
                || std::ranges::any_of(r.variants, [&](const auto& v) { return needsDrop(v.payload); });
        }
        // Static exceptions to a parent's liveness descend with the field or element they describe.
        static inline DropParts childParts(const DropParts& parts, const std::string& step, bool& live) {
            DropParts child;
            for (const auto& [path, state] : parts) if (!path.empty() && path.front() == step) {
                if (path.size() == 1) live = state;
                else child.emplace_back(std::vector<std::string>(path.begin() + 1, path.end()), state);
            }
            return child;
        }
        inline llvm::Function* captureDestructor(const std::vector<ID>& captures, const Layout& group) {
            if (!std::ranges::any_of(captures, [&](ID id) { return needsDrop(id); })) return nullptr;
            if (auto found = captureDestructors.find(captures); found != captureDestructors.end()) return found->second;
            llvm::IRBuilderBase::InsertPointGuard guard(ir);
            auto* destroy = llvm::Function::Create(llvm::FunctionType::get(ir.getVoidTy(), {ir.getPtrTy()}, false),
                llvm::GlobalValue::InternalLinkage, "aoo.destroy.captures", mod);
            captureDestructors.emplace(captures, destroy);
            auto* saved = std::exchange(function, destroy);
            ir.SetInsertPoint(block("entry"));
            for (auto i = captures.size(); i-- > 0;)
                drop(captures[i], offset(destroy->getArg(0), group.offsets[i]), true, {});
            ir.CreateRetVoid();
            function = saved;
            return destroy;
        }
        inline V* functionValue(V* closure, ID from, T* repr) {
            const auto& captures = shape(from).captures;
            auto* empty = llvm::Constant::getNullValue(repr);
            if (captures.empty()) return ir.CreateInsertValue(empty, closure, 0);
            const auto group = layout.captureGroup(captures);
            const auto shared = layout.functionBlock(group);
            auto malloc = mod.getOrInsertFunction("malloc", llvm::FunctionType::get(ir.getPtrTy(), {ir.getInt64Ty()}, false));
            auto* storage = ir.CreateCall(malloc, {ir.getInt64(shared.size)});
            auto* failed = block("capture.alloc.failed");
            auto* ready = block("capture.alloc.ready");
            ir.CreateCondBr(ir.CreateIsNull(storage), failed, ready);
            ir.SetInsertPoint(failed);
            abortAt("function capture allocation failed");
            ir.SetInsertPoint(ready);
            write(ir.getInt64(1), offset(storage, shared.offsets[0]));
            auto* destroy = captureDestructor(captures, group);
            write(destroy ? static_cast<V*>(destroy) : llvm::ConstantPointerNull::get(ir.getPtrTy()),
                offset(storage, shared.offsets[1]));
            const auto& fields = layout.get(from).offsets;
            unsigned member = 0;
            std::uint64_t end = 8;
            for (std::size_t i = 0; i < captures.size(); ++i) {
                if (end < fields[i + 1]) ++member;
                auto* value = ir.CreateExtractValue(closure, ++member);
                write(value, offset(storage, shared.offsets[2] + group.offsets[i]));
                end = fields[i + 1] + layout.get(captures[i]).size;
            }
            auto* callable = ir.CreateInsertValue(empty, ir.CreateExtractValue(closure, 0), 0);
            return ir.CreateInsertValue(callable, storage, 1);
        }
        inline void changeFunctionReferences(ID id, V* addr, bool retain) {
            const auto prefix = layout.functionBlockPrefix();
            auto* storage = read(ir.getPtrTy(), offset(addr, layout.get(id).offsets[1]));
            auto* update = block("capture.ref.update");
            auto* done = block("capture.ref.done");
            ir.CreateCondBr(ir.CreateIsNull(storage), done, update);
            ir.SetInsertPoint(update);
            auto* count = offset(storage, prefix.offsets[0]);
            auto* current = read(ir.getInt64Ty(), count);
            if (retain) {
                write(ir.CreateAdd(current, ir.getInt64(1)), count);
                ir.CreateBr(done);
            }
            else {
                auto* last = block("capture.ref.last");
                auto* release = block("capture.ref.free");
                auto* destroy = block("capture.ref.destroy");
                auto* remaining = ir.CreateSub(current, ir.getInt64(1));
                write(remaining, count);
                ir.CreateCondBr(ir.CreateIsNull(remaining), last, done);
                ir.SetInsertPoint(last);
                auto* destructor = read(ir.getPtrTy(), offset(storage, prefix.offsets[1]));
                ir.CreateCondBr(ir.CreateIsNull(destructor), release, destroy);
                ir.SetInsertPoint(destroy);
                ir.CreateCall(llvm::FunctionType::get(ir.getVoidTy(), {ir.getPtrTy()}, false), destructor, {offset(storage, prefix.offsets[2])});
                ir.CreateBr(release);
                ir.SetInsertPoint(release);
                auto free = mod.getOrInsertFunction("free", llvm::FunctionType::get(ir.getVoidTy(), {ir.getPtrTy()}, false));
                ir.CreateCall(free, {storage});
                ir.CreateBr(done);
            }
            ir.SetInsertPoint(done);
        }
        inline void drop(ID id, V* addr, bool live, const DropParts& parts, bool fieldsOnly = false, bool retain = false) {
            if ((!live && parts.empty()) || !needsDrop(id)) return;
            if (shape(id).form == TypeForm::Iterator) {
                auto* frame = read(ir.getPtrTy(), addr);
                checkRunning(frame, "destroying a running iterator");
                auto* destroy = read(ir.getPtrTy(), offset(frame, destroyOffset));
                ir.CreateCall(destroySignature(), destroy, {frame});
                return;
            }
            if (shape(id).form == TypeForm::Function) {
                changeFunctionReferences(id, addr, retain);
                return;
            }
            if (shape(id).form == TypeForm::Closure) {
                const auto& captures = shape(id).captures;
                for (auto i = captures.size(); i > 0; --i) drop(captures[i - 1], offset(addr, layout.get(id).offsets[i]), live, {}, false, retain);
                return;
            }
            if (shape(id).form == TypeForm::Array) {
                const auto count = *shape(id).length;
                const auto item = shape(id).parts.front();
                std::map<std::uint64_t, std::string> spans{{0, {}}, {count, {}}};
                for (const auto& [path, state] : parts) {
                    const auto& step = path.front();
                    auto end = step.find(']');
                    const auto start = number(std::string_view(step).substr(1, end - 1));
                    const auto width = end + 1 < step.size() ? number(std::string_view(step).substr(end + 2)) : 1;
                    spans[start] = step;
                    spans.try_emplace(start + width);
                }
                for (auto high = spans.rbegin(); high != spans.rend(); ++high) {
                    const auto low = std::next(high);
                    if (low == spans.rend()) break;
                    bool active = live;
                    auto nested = childParts(parts, low->second, active);
                    if (!active && nested.empty()) continue;
                    if (high->first - low->first == 1) {
                        drop(item, element(addr, item, ir.getInt64(low->first)), active, nested, false, retain);
                        continue;
                    }
                    auto entry = ir.GetInsertBlock(), loop = block("drop.element"), done = block("drop.done");
                    ir.CreateBr(loop);
                    ir.SetInsertPoint(loop);
                    auto index = ir.CreatePHI(ir.getInt64Ty(), 2);
                    index->addIncoming(ir.getInt64(high->first), entry);
                    auto next = ir.CreateSub(index, ir.getInt64(1));
                    drop(item, element(addr, item, next), active, nested, false, retain);
                    index->addIncoming(next, ir.GetInsertBlock());
                    ir.CreateCondBr(ir.CreateICmpEQ(next, ir.getInt64(low->first)), done, loop);
                    ir.SetInsertPoint(done);
                }
                return;
            }
            const auto& record = mir.records.at(types.valueType(id));
            if (record.destructor && !fieldsOnly && !retain) {
                ir.CreateCall(reference(targets.at(key(*record.destructor, record.destructorInstance))), {addr});
                return;
            }
            if (record.tag) {
                bool active = live;
                auto nested = childParts(parts, ".", active);
                if (!active || unit(*record.tag)) return;
                auto done = block("drop.enum.done");
                auto tag = read(type(*record.tag), addr);
                auto dispatch = ir.CreateSwitch(tag, done);
                for (const auto& variant : record.variants) if (needsDrop(variant.payload)) {
                    auto arm = block("drop.payload");
                    dispatch->addCase(llvm::cast<llvm::ConstantInt>(bits(type(*record.tag), variant.tag)), arm);
                    ir.SetInsertPoint(arm);
                    drop(variant.payload, offset(addr, layout.get(id).offsets[1]), true, nested, false, retain);
                    ir.CreateBr(done);
                }
                ir.SetInsertPoint(done);
                return;
            }
            for (auto i = record.fields.size(); i-- > 0;) {
                const auto& field = record.fields[i];
                bool active = live;
                auto nested = childParts(parts, "." + field.name, active);
                drop(field.type, offset(addr, layout.get(id).offsets[i]), active, nested, false, retain);
            }
        }
        inline void setLive(const MIR::Place& p, bool live) {
            if (p.path.empty() && liveFlags.contains(p.local)) write(ir.getInt1(live), liveFlags.at(p.local));
        }
        inline void moved(const std::vector<MIR::Operand>& inputs) {
            for (const auto& arg : inputs) if (arg.access == MIR::Access::Move) {
                auto moved = arg.place;
                if (!moved.path.empty() && moved.path.back().kind == MIR::ProjectionKind::Payload) moved.path.pop_back();
                setLive(moved, false);
            }
        }
        inline void instruction(const MIR::Instruction& ins) {
            if (ins.kind == MIR::InstructionKind::Destroy && needsDrop(ins.place.type)
                && (!ins.place.path.empty() || !inlineBuiltins.contains(ins.place.local))) {
                site = ins.at;
                llvm::BasicBlock* done{};
                if (ins.ifLive) {
                    auto active = block("drop.live");
                    done = block("drop.skip");
                    ir.CreateCondBr(read(ir.getInt1Ty(), liveFlags.at(ins.place.local)), active, done);
                    ir.SetInsertPoint(active);
                }
                bool self = body->destructorSelf == ins.place.local && ins.place.path.empty();
                drop(ins.place.type, address(ins.place), ins.destroyRoot, ins.destructionParts, self);
                if (done) { ir.CreateBr(done); ir.SetInsertPoint(done); }
            }
            if (ins.kind == MIR::InstructionKind::Void || ins.kind == MIR::InstructionKind::Dead) setLive(ins.place, false);
            if (ins.kind != MIR::InstructionKind::Assign) return;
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
                    write(cABI.globalAddress(ref), slots.at(dst.local));
                    return;
                }
                auto key = std::tuple{ref.file, ref.declaration.index, ref.declarator};
                write(globalStorage(key, id), slots.at(dst.local));
                return;
            }
            if (op == "capture") {
                const auto& offsets = layout.get(body->signature).offsets;
                write(offset(function->getArg(0), offsets.at(++capture) - offsets[1]), slots[dst.local]);
                return;
            }
            if (op == "parameter") {
                auto incoming = function->getArg(parameter++);
                if (!body->locals[dst.local].owned || body->destructorSelf == dst.local) {
                    write(incoming, slots[dst.local]);
                    return;
                }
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
                auto container = t.form == TypeForm::Nullable ? shape(t.parts.front()) : t;
                auto unitType = type(container.parts.front());
                std::vector<llvm::Constant*> units;
                for (auto unit : ins.stringUnits) units.push_back(llvm::ConstantInt::get(unitType, unit));
                if (container.form == TypeForm::Pointer) units.push_back(llvm::ConstantInt::get(unitType, 0));
                auto chars = llvm::ConstantArray::get(llvm::ArrayType::get(unitType, units.size()), units);
                if (container.form == TypeForm::Array) {
                    // All zero-length arrays share the backend's zero-byte array type.
                    v = container.length == 0 && units.empty() ? llvm::Constant::getNullValue(T) : chars;
                }
                else {
                    auto data = new llvm::GlobalVariable(mod, chars->getType(), true, llvm::GlobalValue::PrivateLinkage, chars, "literal");
                    if (container.form == TypeForm::Slice) {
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
            else if (op == "copy" || op == "read" || op == "move" || op == "capture-value" || op == "as" || op == "widen" || op == "removeMutability" || op == "nullable" || op == "??" || op == "dup") {
                const auto& p = args.at(0).place;
                if (rangeEnds.contains(p.local)) rangeEnds[dst.local] = rangeEnds.at(p.local);
                if (op == "dup") drop(p.type, address(p), true, {}, false, true);
                v = cast(load(p), p.type, id);
            }
            else if (op == "enum-tag") v = read(T, address(args.at(0).place));
            else if (op == "bitcast") v = ir.CreateBitCast(load(args.at(0).place), T);
            else if (op == "success") {
                const auto& source = args.at(0).place;
                v = shape(source.type).form == TypeForm::Nullable ?
                    load(source)
                    : read(T, offset(address(source), layout.get(source.type).offsets[1]));
            }
            else if (op == "propagate-failure") {
                propagate(args.at(0).place, dst);
                return;
            }
            else if (op == "&" && args.size() == 1) v = address(args.front().place);
            else if (op == "condition") v = truth(load(args.at(0).place));
            else if (op.starts_with("aggregate")) {
                aggregate(ins);
                return;
            }
            else if (op.starts_with("lambda.")) {
                v = closureAddress(lambdas.at({body->source.file, number(std::string_view(op).substr(7)), body->instance}));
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
                if (shape(r.type).form == TypeForm::InclusiveRange && !rangeEnds[r.local].second) last = ir.CreateAdd(last, ir.getInt64(1));
                v = ir.CreateInsertValue(llvm::PoisonValue::get(T), element(data(base), t.parts.front(), first), 0);
                v = ir.CreateInsertValue(v, ir.CreateSub(last, first), 1);
            }
            else if (op == "array-expansion") {
                auto& part = args[0].place.path.back();
                auto stride = layout.get(part.type).size;
                ir.CreateMemCpy(offset(address(dst), *part.constantIndex * stride), llvm::MaybeAlign(1), address(args[0].place), llvm::MaybeAlign(1), (*part.endIndex - *part.constantIndex) * stride);
                return;
            }
            else if (op == "variant" || (op.starts_with("symbol.") && t.form == TypeForm::Nominal && ins.target)) {
                auto& member = variant(id, *ins.target);
                const auto& rec = mir.records.at(types.valueType(id));
                auto ptr = address(dst);
                write(llvm::Constant::getNullValue(T), ptr);
                if (!unit(*rec.tag)) write(bits(type(*rec.tag), member.tag), ptr);
                if (!args.empty()) write(load(args[0].place), offset(ptr, layout.get(id).offsets[1]));
                return;
            }
            else if (op == "payload-binding" || op == "iteration-binding") {
                if (!body->locals[dst.local].owned) {
                    write(address(args[0].place), slots[dst.local]);
                    return;
                }
                v = load(args[0].place);
            }
            else if (op == "iterator") v = createBuiltinIterator(ins);
            else if (op.starts_with("symbol.") && ins.target) {
                if (cABI.hasFunction(*ins.target)) v = cABI.functionAddress(*ins.target);
                else if (auto it = targets.find(key(*ins.target, ins.instance)); it != targets.end()) v = closureAddress(it->second);
                else fail("missing function " + op);
            }
            else v = operation(op, id, args);
            if (!v || v->getType() != T) fail("inconsistent MIR result for " + op);
            write(v, address(dst));
        }
        inline llvm::FunctionType* resumeSignature() {
            return llvm::FunctionType::get(ir.getInt8Ty(), {ir.getPtrTy(), ir.getPtrTy(), ir.getPtrTy(), ir.getInt1Ty()}, false);
        }
        inline llvm::FunctionType* destroySignature() {
            return llvm::FunctionType::get(ir.getVoidTy(), {ir.getPtrTy()}, false);
        }
        inline V* nullPointer() { return llvm::ConstantPointerNull::get(ir.getPtrTy()); }
        inline V* state(V* frame) { return read(ir.getInt32Ty(), offset(frame, stateOffset)); }
        inline void setState(V* frame, std::uint32_t next) { write(ir.getInt32(next), offset(frame, stateOffset)); }
        inline void guard(V* forbidden, const char* message) {
            auto* failure = block("iterator.panic");
            auto* ready = block("iterator.ready");
            ir.CreateCondBr(forbidden, failure, ready);
            ir.SetInsertPoint(failure);
            abortAt(message);
            ir.SetInsertPoint(ready);
        }
        inline void checkRunning(V* frame, const char* message) {
            guard(ir.CreateICmpEQ(state(frame), ir.getInt32(running)), message);
        }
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
        inline V* frameStorage(MIR::LocalID destination, std::uint64_t size, unsigned alignment) {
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
            const bool range = source.form == TypeForm::Range || source.form == TypeForm::InclusiveRange;
            const bool inclusive = source.form == TypeForm::InclusiveRange;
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

        inline V* createBuiltinIterator(const MIR::Instruction& ins) {
            const auto& p = ins.inputs.front().place;
            const auto id = types.valueType(p.type);
            auto* frame = ins.inlineFrame ? frameStorage(ins.place.local, builtinSize, 8) : nullptr;
            const bool heap = frame == nullptr;
            if (heap) frame = heapFrame(builtinSize);
            frameHeader(frame, builtinResume(id), builtinDestructor(), heap);
            const auto form = shape(id).form;
            if (form == TypeForm::Range || form == TypeForm::InclusiveRange) {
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

        inline void iteratorNext(const MIR::Exit& e) {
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

        inline void iteratorResume(const MIR::Exit& e) {
            const auto& iterator = e.inputs.front().place;
            const auto& signature = shape(iterator.type);
            const auto& destination = *e.result;
            auto* frame = load(iterator);
            auto* target = address(destination);
            if (shape(signature.parts.back()).name == "^") {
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
        inline void dispatch(const MIR::Exit& e) {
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
                if (form == TypeForm::Nullable) valid = truth(tag);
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
        inline void call(const MIR::Exit& e) {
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
                auto* table = read(ir.getPtrTy(), offset(slot(receiver.local), 8));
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
                    if (calleeType.form == TypeForm::Function) {
                        auto closure = calleeType;
                        closure.form = TypeForm::Closure;
                        auto compatible = types.ids.find(closure);
                        auto* storage = read(ir.getPtrTy(), offset(address(callee), layout.get(sig).offsets[1]));
                        auto* group = offset(storage, layout.functionBlockPrefix().offsets[2]);
                        if (compatible != types.ids.end() && mir.cClosures.contains(compatible->second)) {
                            auto* native = block("invoke.c");
                            auto* captured = block("invoke.captured");
                            auto* done = block("invoke.done");
                            ir.CreateCondBr(ir.CreateIsNull(storage), native, captured);
                            ir.SetInsertPoint(native);
                            callClosure(compatible->second, callable, args, address(*e.result));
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
        inline void exit(const MIR::Exit& e) {
            site = e.at;
            switch (e.kind) {
                case MIR::ExitKind::Jump: ir.CreateBr(blocks[e.edges[0]]); break;
                case MIR::ExitKind::Branch: ir.CreateCondBr(truth(load(e.inputs[0].place)), blocks[e.edges[0]], blocks[e.edges[1]]); break;
                case MIR::ExitKind::Check: ir.CreateCondBr(check(e), blocks[e.edges[0]], blocks[e.edges[1]]); break;
                case MIR::ExitKind::Switch: dispatch(e); break;
                case MIR::ExitKind::Call: call(e); break;
                case MIR::ExitKind::Return:
                    if (generatorFrame) {
                        if (!e.inputs.empty()) write(load(e.inputs[0].place), function->getArg(2));
                        setState(generatorFrame, finished);
                        ir.CreateRet(ir.getInt8(returned));
                    }
                    else if (unit(body->result)) ir.CreateRetVoid();
                    else if (e.inputs.empty()) fail("missing return value");
                    else ir.CreateRet(load(e.inputs[0].place));
                    break;
                case MIR::ExitKind::Panic: {
                    auto& op = e.operation;
                    abortAt(op == "index-bounds" ?
                        "index out of bounds"
                        : op == "slice-bounds" ?
                            "slice out of bounds"
                            : op == "/" || op == "%" ?
                                "division by zero"
                                : op == "<<" || op == ">>" ?
                                    "shift out of range"
                                    : "integer overflow");
                    break;
                }
                case MIR::ExitKind::Unreachable: ir.CreateUnreachable(); break;
                case MIR::ExitKind::Yield:
                    if (!e.inputs.empty()) write(load(e.inputs.front().place), function->getArg(1));
                    setState(generatorFrame, static_cast<std::uint32_t>(e.edges.front()));
                    ir.CreateRet(ir.getInt8(yielded));
                    break;
                case MIR::ExitKind::GeneratorStart:
                    fail("generator creation entry emitted as a resumption block");
            }
        }
        // MIR calls, function values, constant helpers and implicit destructors all enter here.
        // Register before visiting the body so mutually recursive references share one definition.
        inline llvm::Function* reference(std::size_t i) {
            if (functions[i]) return functions[i];
            const auto& f = mir.functions[i];
            std::size_t count = f.lambda && !shape(f.signature).captures.empty();
            for (const auto& op : f.blocks.front().instructions)
                if (op.kind == MIR::InstructionKind::Assign && op.operation == "parameter") ++count;
            auto name = "aoo." + std::to_string(f.source.file) + "." + std::to_string(f.source.declaration.index) + "." + f.name;
            if (f.instance) name += "." + std::to_string(*f.instance);
            auto fn = llvm::Function::Create(signature(f.result, count), llvm::GlobalValue::InternalLinkage, name, mod);
            pending.push_back(i);
            return functions[i] = fn;
        }

        inline std::optional<std::size_t> inlineCallee(const MIR::Exit& exit) const {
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
            for (MIR::LocalID id = 0; id < slots.size(); ++id) if (!slots[id]) {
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
            const auto addState = [&](std::uint32_t state, const MIR::Exit& exit) {
                auto* select = block("iterator.state");
                dispatch->addCase(ir.getInt32(state), select);
                ir.SetInsertPoint(select);
                ir.CreateCondBr(function->getArg(3), blocks.at(exit.edges[1]), blocks.at(exit.edges[0]));
            };
            addState(0, *start.exit);
            for (const auto& b : body->blocks) if (b.exit->kind == MIR::ExitKind::Yield)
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
            auto entry = llvm::BasicBlock::Create(mod.getContext(), "entry", function);
            ir.SetInsertPoint(entry);
            for (const auto& b : body->blocks) for (const auto& op : b.instructions)
                if (op.ifLive && needsDrop(op.place.type) && !liveFlags.contains(op.place.local)) {
                    auto flag = ir.CreateAlloca(ir.getInt1Ty());
                    write(ir.getFalse(), flag);
                    liveFlags[op.place.local] = flag;
                }
            for (const auto& local : body->locals) {
                site = local.at;
                auto storage = ir.CreateAlloca(type(local.type), nullptr, local.name);
                storage->setAlignment(llvm::Align(layout.get(local.type).alignment));
                auto pointer = ir.CreateAlloca(ir.getPtrTy());
                write(storage, pointer);
                slots.push_back(pointer);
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
        inline Emitter(const MIR::Program& mir, const TypeTable& types, const SourceManager& sources, llvm::Module& mod, CABI& cABI) :
            mir(mir),
            types(types),
            sources(sources),
            mod(mod),
            ir(mod),
            layout(mir, types),
            cABI(cABI)
        {}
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
                else if (f.lambda) lambdas.emplace(Ref{f.source.file, f.lambda->index, f.instance}, i);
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