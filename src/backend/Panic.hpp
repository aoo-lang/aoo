#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>

#include "utf8.hpp"

namespace AOO::Backend {
    inline llvm::GlobalVariable* panicWideText(llvm::Module& module, std::string_view text) {
        std::vector<std::uint16_t> units;
        units.reserve(text.size());
        for (std::size_t offset = 0; offset < text.size();) {
            const auto decoded = Frontend::decodeUTF8(text, offset);
            offset += decoded.width;
            const auto code = decoded.value < 0 ? 0xfffdu : static_cast<std::uint32_t>(decoded.value);
            if (code > 0xffff) {
                const auto pair = code - 0x10000;
                units.push_back(static_cast<std::uint16_t>(0xd800 | (pair >> 10)));
                units.push_back(static_cast<std::uint16_t>(0xdc00 | (pair & 1023)));
            } else {
                if (code == '\n') units.push_back('\r');
                units.push_back(static_cast<std::uint16_t>(code));
            }
        }
        auto* value = llvm::ConstantDataArray::get(module.getContext(), units);
        auto* storage = new llvm::GlobalVariable(module, value->getType(), true, llvm::GlobalValue::PrivateLinkage, value);
        storage->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
        return storage;
    }

    inline llvm::Function* emitPanic(llvm::Module& module, llvm::Function* flushConsole) {
        auto& context = module.getContext();
        llvm::IRBuilder<> ir(module);
        auto* pointer = ir.getPtrTy();
        auto* i32 = ir.getInt32Ty();
        auto* i64 = ir.getInt64Ty();
        auto* unit = ir.getVoidTy();
        const auto type = [](llvm::Type* result, llvm::ArrayRef<llvm::Type*> params) {
            return llvm::FunctionType::get(result, params, false);
        };
        const auto call = [&](llvm::StringRef name, llvm::Type* result, llvm::ArrayRef<llvm::Type*> params,
                              llvm::ArrayRef<llvm::Value*> args) {
            return ir.CreateCall(module.getOrInsertFunction(name, type(result, params)), args);
        };
        auto* panic = llvm::Function::Create(type(unit, {pointer, i64, pointer, i64}), llvm::GlobalValue::InternalLinkage,
            "aoo.panic", module);
        panic->addFnAttr(llvm::Attribute::NoReturn);
        const auto block = [&](const char* name) { return llvm::BasicBlock::Create(context, name, panic); };
        auto* entry = block("entry");
        auto* handle = block("console.handle");
        auto* utf8 = block("write.utf8");
        auto* utf16 = block("write.utf16");
        auto* finish = block("finish");

        ir.SetInsertPoint(entry);
        auto* mode = ir.CreateAlloca(i32);
        auto* written = ir.CreateAlloca(i32);
        auto* out = call("__acrt_iob_func", pointer, {i32}, {ir.getInt32(1)});
        call("fflush", i32, {pointer}, {out});
        if (flushConsole) {
            auto* stream = ir.CreateAlloca(ir.getInt1Ty());
            ir.CreateStore(ir.getFalse(), stream);
            ir.CreateCall(flushConsole, {stream});
            ir.CreateStore(ir.getTrue(), stream);
            ir.CreateCall(flushConsole, {stream});
        }
        auto* err = call("__acrt_iob_func", pointer, {i32}, {ir.getInt32(2)});
        auto* descriptor = call("_fileno", i32, {pointer}, {err});
        ir.CreateCondBr(ir.CreateICmpSGE(descriptor, ir.getInt32(0)), handle, utf8);

        ir.SetInsertPoint(handle);
        auto* console = ir.CreateIntToPtr(call("_get_osfhandle", i64, {i32}, {descriptor}), pointer);
        auto* isConsole = call("GetConsoleMode", i32, {pointer, pointer}, {console, mode});
        ir.CreateCondBr(ir.CreateIsNotNull(isConsole), utf16, utf8);

        const auto write = [&](llvm::BasicBlock* start, llvm::Type* element, llvm::Value* text, llvm::Value* length,
                               const auto& writeChunk) {
            auto* loop = block("write.loop");
            auto* step = block("write.step");
            ir.SetInsertPoint(start);
            ir.CreateCondBr(ir.CreateIsNull(length), finish, loop);
            ir.SetInsertPoint(loop);
            auto* offset = ir.CreatePHI(i64, 2);
            offset->addIncoming(ir.getInt64(0), start);
            auto* rest = ir.CreateSub(length, offset);
            auto* next = ir.CreateInBoundsGEP(element, text, offset);
            auto [count, success] = writeChunk(next, rest);
            ir.CreateCondBr(success, step, finish);
            ir.SetInsertPoint(step);
            auto* end = ir.CreateAdd(offset, count);
            offset->addIncoming(end, step);
            ir.CreateCondBr(ir.CreateICmpULT(end, length), loop, finish);
        };

        write(utf8, ir.getInt8Ty(), panic->getArg(0), panic->getArg(1), [&](auto* bytes, auto* rest) {
            auto* count = call("fwrite", i64, {pointer, i64, i64, pointer}, {bytes, ir.getInt64(1), rest, err});
            return std::pair{count, ir.CreateIsNotNull(count)};
        });
        write(utf16, ir.getInt16Ty(), panic->getArg(2), panic->getArg(3), [&](auto* units, auto* rest) {
            auto* max = ir.getInt64(0x7fffffff);
            auto* chunk = ir.CreateTrunc(ir.CreateSelect(ir.CreateICmpULT(rest, max), rest, max), i32);
            ir.CreateStore(ir.getInt32(0), written);
            auto* status = call("WriteConsoleW", i32, {pointer, pointer, i32, pointer, pointer},
                {console, units, chunk, written, llvm::Constant::getNullValue(pointer)});
            auto* count = ir.CreateLoad(i32, written);
            auto* success = ir.CreateAnd(ir.CreateIsNotNull(status), ir.CreateIsNotNull(count));
            return std::pair{ir.CreateZExt(count, i64), success};
        });

        ir.SetInsertPoint(finish);
        call("fflush", i32, {pointer}, {err});
        call("_set_abort_behavior", i32, {i32, i32}, {ir.getInt32(0), ir.getInt32(3)});
        call("abort", unit, {}, {});
        ir.CreateUnreachable();
        return panic;
    }
} // namespace AOO::Backend