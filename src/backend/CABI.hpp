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
#include <llvm/IR/GlobalAlias.h>
#include <llvm/IR/Module.h>
#include <llvm/Linker/Linker.h>

#include "CNativeDeclarations.hpp"
#include "types/semanticTypes.hpp"

namespace AOO::Backend {
    // Emit the call in Clang's module so that internal and inline definitions,
    // DLL imports and target attributes are handled by the same code generator.
    struct CABI {
        struct Part {
            llvm::Type* memory;
            llvm::Type* direct;
            bool indirect;
            llvm::Attribute::AttrKind extension;
        };
        struct Signature {
            llvm::FunctionType* type;
            llvm::AttributeList attributes;
            Part result;
            std::vector<Part> arguments;
        };
    private:
        using Site = CNativeDeclarations::Site;
        const CNativeDeclarations& native;
        llvm::Module& module;
        const Frontend::TypeTable& types;
        std::map<Frontend::FileID, std::unique_ptr<clang::CodeGenerator>> generators;
        std::map<std::pair<Site, std::vector<Frontend::SemanticTypeID>>, llvm::FunctionCallee> calls;
        std::map<Site, llvm::GlobalVariable*> globalDeclarations;
        std::map<Site, llvm::Constant*> addresses;
        std::map<Frontend::SemanticTypeID, Signature> signatures;

        inline clang::CodeGenerator& generator(Frontend::FileID file) {
            auto& gen = generators[file];
            if (!gen) {
                auto& unit = *native.units.at(file);
                gen = clang::CreateLLVMCodeGen(
                    unit.getDiagnostics(),
                    "C headers",
                    unit.getVirtualFileSystemPtr(),
                    unit.getPreprocessor().getHeaderSearchInfo().getHeaderSearchOpts(),
                    unit.getPreprocessor().getPreprocessorOpts(),
                    unit.getCodeGenOpts(),
                    module.getContext()
                );
                gen->Initialize(unit.getASTContext());
                for (auto* decl : unit.getASTContext().getTranslationUnitDecl()->decls())
                    if (auto* fn = llvm::dyn_cast<clang::FunctionDecl>(decl); fn && fn->doesThisDeclarationHaveABody())
                        gen->HandleTopLevelDecl(clang::DeclGroupRef(fn));
            }
            return *gen;
        }

        inline clang::QualType clangType(Frontend::FileID file, Frontend::SemanticTypeID id) const {
            auto& ctx = native.units.at(file)->getASTContext();
            const auto& t = types[types.valueType(id)];
            if (t.form == Frontend::TypeForm::Nullable || t.form == Frontend::TypeForm::Pointer || t.form == Frontend::TypeForm::Closure) return ctx.VoidPtrTy;
            if (t.name == "f64") return ctx.DoubleTy;
            if (t.name == "f32") return ctx.FloatTy;
            if (t.name == "bool") return ctx.BoolTy;
            if (t.name == "void" || t.name == "^") return ctx.VoidTy;
            if (auto width = Frontend::TypeTable::width(t.name)) return ctx.getIntTypeForBitwidth(width, t.name.starts_with('i'));
            if (t.declaration) {
                if (auto record = native.records.find({file, *t.declaration}); record != native.records.end())
                    return ctx.getCanonicalTagType(record->second);
            }
            throw std::runtime_error("could not classify C type " + types.spelling(id));
        }

        // Windows x64 classifies each slot independently. Use the record's own
        // ASTContext even when a signature mixes public and private headers.
        inline Part classify(Frontend::SemanticTypeID id, bool result) {
            const auto& t = types[types.valueType(id)];
            auto file = t.declaration ? t.declaration->first : native.units.begin()->first;
            auto& ctx = native.units.at(file)->getASTContext();
            auto& gen = generator(file);
            auto qt = clangType(file, id);
            std::vector<clang::QualType> args;
            if (!result) args.push_back(qt);
            auto proto = ctx.getFunctionType(result ? qt : ctx.VoidTy, args, {}).getCanonicalType();
            auto& abi = clang::CodeGen::arrangeFreeFunctionType(gen.CGM(), ctx.getCanonicalType(proto).castAs<clang::FunctionProtoType>());
            const auto& info = result ? abi.getReturnInfo() : abi.arguments().front().info;
            if (!info.isIgnore() && !info.isIndirect() && !info.isDirect() && !info.isExtend())
                throw std::runtime_error("unsupported Windows x64 C signature");
            auto ext = llvm::Attribute::None;
            if (info.isExtend()) ext = info.isSignExt() ? llvm::Attribute::SExt : llvm::Attribute::ZExt;
            return {
                qt->isVoidType() ? nullptr : clang::CodeGen::convertTypeForMemory(gen.CGM(), qt),
                info.isDirect() || info.isExtend() ? info.getCoerceToType() : nullptr,
                info.isIndirect(),
                ext
            };
        }

        inline llvm::Function* bridge(clang::CodeGenerator& gen, llvm::FunctionType* signature, const std::string& name) {
            return llvm::Function::Create(signature, llvm::GlobalValue::ExternalLinkage, name, *gen.GetModule());
        }

    public:
        inline CABI(const CNativeDeclarations& native, llvm::Module& module, const Frontend::TypeTable& types) :
            native(native),
            module(module),
            types(types)
        {}

        inline const Signature& signature(Frontend::SemanticTypeID id) {
            if (auto it = signatures.find(id); it != signatures.end()) return it->second;
            auto& ctx = module.getContext();
            const auto& parts = types[id].parts;
            Signature sig{nullptr, {}, classify(parts.front(), true), {}};
            std::vector<llvm::Type*> args;
            auto ptr = llvm::PointerType::getUnqual(ctx);
            if (sig.result.indirect) {
                args.push_back(ptr);
                sig.attributes = sig.attributes.addParamAttribute(ctx, 0, llvm::Attribute::getWithStructRetType(ctx, sig.result.memory));
            }
            if (sig.result.extension != llvm::Attribute::None)
                sig.attributes = sig.attributes.addRetAttribute(ctx, sig.result.extension);
            if (types[parts.front()].name == "^")
                sig.attributes = sig.attributes.addFnAttribute(ctx, llvm::Attribute::NoReturn);
            for (std::size_t i = 1; i < parts.size(); ++i) {
                const auto part = classify(parts[i], false);
                sig.arguments.push_back(part);
                if (part.extension != llvm::Attribute::None)
                    sig.attributes = sig.attributes.addParamAttribute(ctx, args.size(), part.extension);
                if (part.indirect || part.direct) args.push_back(part.indirect ? ptr : part.direct);
            }
            sig.type = llvm::FunctionType::get(sig.result.direct ? sig.result.direct : llvm::Type::getVoidTy(ctx), args, false);
            return signatures.emplace(id, std::move(sig)).first->second;
        }

        inline bool hasFunction(Frontend::DeclarationRef ref) const {
            auto it = native.declarations.find({ref.file, ref.declaration.index});
            return it != native.declarations.end() && llvm::isa<clang::FunctionDecl>(it->second);
        }

        inline llvm::Constant* functionAddress(Frontend::DeclarationRef ref) {
            Site site{ref.file, ref.declaration.index};
            auto& entry = addresses[site];
            if (entry) return entry;
            auto& gen = generator(ref.file);
            auto* decl = llvm::cast<clang::FunctionDecl>(native.declarations.at(site));
            auto* fn = llvm::cast<llvm::Function>(gen.GetAddrOfGlobal(decl, false)->stripPointerCasts());
            std::string name = fn->getName().str();
            if (!decl->isExternallyVisible()) {
                name = "aoo.c.address." + std::to_string(ref.file) + "." + std::to_string(ref.declaration.index);
                llvm::GlobalAlias::create(llvm::GlobalValue::ExternalLinkage, name, fn);
            }
            return entry = llvm::cast<llvm::Constant>(module.getOrInsertFunction(name, fn->getFunctionType()).getCallee());
        }

        inline bool hasGlobal(Frontend::DeclarationRef ref) const {
            auto it = native.declarations.find({ref.file, ref.declaration.index});
            return it != native.declarations.end() && llvm::isa<clang::VarDecl>(it->second);
        }

        inline llvm::Constant* globalAddress(Frontend::DeclarationRef ref) {
            Site site{ref.file, ref.declaration.index};
            auto& entry = globalDeclarations[site];
            if (entry) return entry;
            auto& gen = generator(ref.file);
            auto* decl = llvm::cast<clang::VarDecl>(native.declarations.at(site));
            if (decl->isThisDeclarationADefinition() != clang::VarDecl::DeclarationOnly)
                gen.HandleTopLevelDecl(clang::DeclGroupRef(const_cast<clang::VarDecl*>(decl)));
            auto* global = llvm::cast<llvm::GlobalVariable>(gen.GetAddrOfGlobal(decl, false)->stripPointerCasts());
            auto name = global->getName().str();
            if (!decl->isExternallyVisible()) {
                name = "aoo.c.data." + std::to_string(ref.file) + "." + std::to_string(ref.declaration.index);
                llvm::GlobalAlias::create(llvm::GlobalValue::ExternalLinkage, name, global);
            }
            entry = llvm::cast<llvm::GlobalVariable>(module.getOrInsertGlobal(name, global->getValueType()));
            entry->setDLLStorageClass(global->getDLLStorageClass());
            entry->setThreadLocalMode(global->getThreadLocalMode());
            return entry;
        }

        inline llvm::FunctionCallee call(Frontend::DeclarationRef ref, const std::vector<Frontend::SemanticTypeID>& arguments) {
            Site site{ref.file, ref.declaration.index};
            auto& entry = calls[{site, arguments}];
            if (entry) return entry;
            auto& gen = generator(ref.file);
            auto* decl = llvm::cast<clang::FunctionDecl>(native.declarations.at(site));
            auto& ctx = decl->getASTContext();
            auto* prototype = decl->getType()->getAs<clang::FunctionProtoType>();
            const bool emptyParentheses = prototype == nullptr;
            if (emptyParentheses) {
                const auto* type = decl->getType()->castAs<clang::FunctionType>();
                clang::FunctionProtoType::ExtProtoInfo info;
                info.ExtInfo = type->getExtInfo();
                prototype = ctx.getFunctionType(type->getReturnType(), {}, info)->castAs<clang::FunctionProtoType>();
            }
            std::vector<clang::CanQualType> argTypes;
            for (std::size_t i = 0; i < arguments.size(); ++i) {
                argTypes.push_back(ctx.getCanonicalParamType(i < prototype->getNumParams() ? prototype->getParamType(i) : clangType(ref.file, arguments[i])));
            }
            const auto& abi = clang::CodeGen::arrangeFreeFunctionCall(
                gen.CGM(),
                ctx.getCanonicalType(prototype->getReturnType()),
                argTypes,
                prototype->getExtInfo(),
                clang::CodeGen::RequiredArgs::forPrototypePlus(prototype, 0),
                nullptr
            );
            auto* callee = llvm::cast<llvm::Function>(gen.GetAddrOfGlobal(decl, false)->stripPointerCasts());
            auto* fnType = clang::CodeGen::convertFreeFunctionType(gen.CGM(), decl);
            if (!fnType) throw std::runtime_error("incomplete C function ABI");
            if (emptyParentheses) fnType = llvm::FunctionType::get(fnType->getReturnType(), fnType->params(), false);
            llvm::IRBuilder<> ir(*gen.GetModule());
            std::vector<llvm::Type*> ptrs(arguments.size() + 1, ir.getPtrTy());
            auto* fn = bridge(gen, llvm::FunctionType::get(ir.getVoidTy(), ptrs, false), "aoo.c.call." + std::to_string(calls.size()));
            ir.SetInsertPoint(llvm::BasicBlock::Create(fn->getContext(), "entry", fn));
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
                ir.CreateMemCpy(
                    fn->getArg(0),
                    llvm::Align(1),
                    indirectResult,
                    indirectResult->getAlign(),
                    ctx.getTypeSizeInChars(prototype->getReturnType()).getQuantity()
                );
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