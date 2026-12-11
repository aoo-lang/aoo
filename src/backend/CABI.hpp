#pragma once

#include <algorithm>
#include <cstddef>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <clang/AST/GlobalDecl.h>
#include <clang/CodeGen/CGFunctionInfo.h>
#include <clang/CodeGen/CodeGenABITypes.h>
#include <clang/CodeGen/ModuleBuilder.h>
#include <clang/Frontend/ASTUnit.h>
#include <clang/Lex/Preprocessor.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/Linker/Linker.h>

#include "CNativeDeclarations.hpp"
#include "types/semanticTypes.hpp"

namespace AOO::Backend {
    // Emit the call in Clang's module so that internal and inline definitions,
    // DLL imports and target attributes are handled by the same code generator.
    struct CABI {
    private:
        using Site = CNativeDeclarations::Site;
        const CNativeDeclarations& native;
        llvm::Module& module;
        const TypeTable& types;
        std::map<FileID, std::unique_ptr<clang::CodeGenerator>> generators;
        std::map<std::pair<Site, std::vector<SemanticTypeID>>, llvm::FunctionCallee> calls;
        std::map<Site, llvm::FunctionCallee> globals;

        inline clang::CodeGenerator& generator(FileID file) {
            auto& gen = generators[file];
            if (!gen) {
                auto& unit = *native.units.at(file);
                gen = clang::CreateLLVMCodeGen(unit.getDiagnostics(), "C headers", unit.getVirtualFileSystemPtr(),
                                               unit.getPreprocessor().getHeaderSearchInfo().getHeaderSearchOpts(), unit.getPreprocessor().getPreprocessorOpts(), unit.getCodeGenOpts(), module.getContext());
                gen->Initialize(unit.getASTContext());
                for (auto* decl : unit.getASTContext().getTranslationUnitDecl()->decls())
                    if (auto* fn = llvm::dyn_cast<clang::FunctionDecl>(decl); fn && fn->doesThisDeclarationHaveABody())
                        gen->HandleTopLevelDecl(clang::DeclGroupRef(fn));
            }
            return *gen;
        }

        inline clang::QualType extraType(FileID file, SemanticTypeID id) const {
            auto& ctx = native.units.at(file)->getASTContext();
            const auto& t = types[types.valueType(id)];
            if (t.form == TypeForm::Nullable || t.form == TypeForm::Pointer || t.form == TypeForm::Closure) return ctx.VoidPtrTy;
            if (t.name == "f64") return ctx.DoubleTy;
            if (auto width = TypeTable::width(t.name)) return ctx.getIntTypeForBitwidth(width, t.name.starts_with('i'));
            if (t.declaration) {
                if (auto record = native.records.find({file, *t.declaration}); record != native.records.end())
                    return ctx.getCanonicalTagType(record->second);
            }
            throw std::runtime_error("could not classify variadic C argument " + types.spelling(id));
        }

        inline llvm::Function* bridge(clang::CodeGenerator& gen, llvm::FunctionType* signature, const std::string& name) {
            return llvm::Function::Create(signature, llvm::GlobalValue::ExternalLinkage, name, *gen.GetModule());
        }

    public:
        inline CABI(const CNativeDeclarations& native, llvm::Module& module, const TypeTable& types)
            : native(native), module(module), types(types) {}

        inline bool hasGlobal(DeclarationRef ref) const {
            auto it = native.declarations.find({ref.file, ref.declaration.index});
            return it != native.declarations.end() && llvm::isa<clang::VarDecl>(it->second);
        }

        inline llvm::Value* global(llvm::IRBuilder<>& caller, DeclarationRef ref) {
            Site site{ref.file, ref.declaration.index};
            auto& entry = globals[site];
            if (!entry) {
                auto& gen = generator(ref.file);
                auto* variable = llvm::cast<clang::VarDecl>(native.declarations.at(site));
                if (variable->isThisDeclarationADefinition() != clang::VarDecl::DeclarationOnly)
                    gen.HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::VarDecl*>(variable)));
                auto* ptr = gen.GetAddrOfGlobal(variable, false);
                auto* fn = bridge(gen, llvm::FunctionType::get(caller.getPtrTy(), false),
                                  "aoo.c.global." + std::to_string(ref.file) + "." + std::to_string(ref.declaration.index));
                llvm::IRBuilder<> ir(llvm::BasicBlock::Create(module.getContext(), "entry", fn));
                ir.CreateRet(ptr);
                entry = module.getOrInsertFunction(fn->getName(), fn->getFunctionType());
            }
            return caller.CreateCall(entry);
        }

        inline llvm::FunctionCallee call(DeclarationRef ref, const std::vector<SemanticTypeID>& arguments) {
            Site site{ref.file, ref.declaration.index};
            auto& entry = calls[{site, arguments}];
            if (entry) return entry;
            auto& gen = generator(ref.file);
            auto* decl = llvm::cast<clang::FunctionDecl>(native.declarations.at(site));
            auto& ctx = decl->getASTContext();
            auto* prototype = decl->getType()->castAs<clang::FunctionProtoType>();
            std::vector<clang::CanQualType> argTypes;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                if (types[types.withoutOuterAttributes(arguments[i])].form == TypeForm::Closure)
                    throw std::runtime_error("native C callback arguments require C-compatible closure code generation");
                argTypes.push_back(ctx.getCanonicalParamType(i < prototype->getNumParams() ? prototype->getParamType(i) : extraType(ref.file, arguments[i])));
            }
            const auto& abi = clang::CodeGen::arrangeFreeFunctionCall(gen.CGM(), ctx.getCanonicalType(prototype->getReturnType()),
                                                                      argTypes, prototype->getExtInfo(), clang::CodeGen::RequiredArgs::forPrototypePlus(prototype, 0));
            auto* callee = llvm::cast<llvm::Function>(gen.GetAddrOfGlobal(decl, false)->stripPointerCasts());
            auto* fnType = clang::CodeGen::convertFreeFunctionType(gen.CGM(), decl);
            if (!fnType) throw std::runtime_error("incomplete C function ABI");
            llvm::IRBuilder<> ir(module.getContext());
            std::vector<llvm::Type*> ptrs(arguments.size() + 1, ir.getPtrTy());
            auto* fn = bridge(gen, llvm::FunctionType::get(ir.getVoidTy(), ptrs, false), "aoo.c.call." + std::to_string(calls.size()));
            ir.SetInsertPoint(llvm::BasicBlock::Create(module.getContext(), "entry", fn));
            std::vector<llvm::Value*> args;
            auto temporary = [&](clang::QualType qt, llvm::Align alignment) {
                auto* slot = ir.CreateAlloca(clang::CodeGen::convertTypeForMemory(gen.CGM(), qt));
                slot->setAlignment(std::max(alignment, llvm::Align(16)));
                return slot;
            };
            const auto& result = abi.getReturnInfo();
            llvm::AllocaInst* indirectResult = nullptr;
            if (result.isIndirect()) {
                indirectResult = temporary(prototype->getReturnType(), result.getIndirectAlign().getAsAlign());
                args.push_back(indirectResult);
            }
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                const auto& info = abi.arguments()[i].info;
                auto* address = fn->getArg(i + 1);
                if (info.isIgnore()) continue;
                if (info.isIndirect()) {
                    auto* copy = temporary(argTypes[i], info.getIndirectAlign().getAsAlign());
                    ir.CreateMemCpy(copy, copy->getAlign(), address, llvm::Align(1), ctx.getTypeSizeInChars(argTypes[i]).getQuantity());
                    args.push_back(copy);
                }
                else if (info.isDirect() || info.isExtend())
                    args.push_back(ir.CreateAlignedLoad(info.getCoerceToType(), address, llvm::Align(1)));
                else throw std::runtime_error("unsupported argument classification in Windows x64 C ABI");
            }
            auto* value = ir.CreateCall(fnType, callee, args);
            value->setCallingConv(callee->getCallingConv());
            value->setAttributes(callee->getAttributes());
            if (indirectResult)
                ir.CreateMemCpy(fn->getArg(0), llvm::Align(1), indirectResult, indirectResult->getAlign(),
                                ctx.getTypeSizeInChars(prototype->getReturnType()).getQuantity());
            else if (!fnType->getReturnType()->isVoidTy()) ir.CreateAlignedStore(value, fn->getArg(0), llvm::Align(1));
            if (decl->isNoReturn()) ir.CreateUnreachable();
            else ir.CreateRetVoid();
            entry = module.getOrInsertFunction(fn->getName(), fn->getFunctionType());
            return entry;
        }

        inline void link() {
            for (auto& [file, gen] : generators) {
                gen->HandleTranslationUnit(native.units.at(file)->getASTContext());
                auto definitions = gen->ReleaseModule();
                if (!definitions || llvm::Linker::linkModules(module, std::move(definitions), llvm::Linker::Flags::LinkOnlyNeeded))
                    throw std::runtime_error("could not link C header definitions");
            }
        }
    };
} // namespace AOO::Backend