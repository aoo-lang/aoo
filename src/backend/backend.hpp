#pragma once

#include <filesystem>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include <lld/Common/Driver.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Verifier.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Transforms/IPO/Internalize.h>
#include <llvm/Transforms/Utils/Cloning.h>

#include "Emitter.hpp"
#include "LinkDiagnostics.hpp"
#include "TargetOptions.hpp"
#include "mir/mir.hpp"

LLD_HAS_DRIVER(coff)

namespace AOO::Backend {
    struct Outputs {
        std::optional<std::filesystem::path> ir, assembly, object, executable;
    };
    struct Options {
        unsigned optimization = 0;
        bool size = false;
        std::vector<std::filesystem::path> objects;
        std::vector<std::string> libraryPaths, libraries;
        CRuntime crt = CRuntime::Static;
        WindowsSubsystem subsystem = WindowsSubsystem::Console;
        Frontend::WarningOptions warnings;
    };

    namespace detail {
        inline std::string utf8(const std::filesystem::path& path) {
            auto s = path.u8string();
            return {s.begin(), s.end()};
        }

        inline void verify(const llvm::Module& module) {
            std::string diagnostics;
            llvm::raw_string_ostream out(diagnostics);
            if (llvm::verifyModule(module, &out)) throw std::runtime_error("invalid LLVM IR: " + diagnostics);
        }

        inline void optimize(llvm::Module& module, llvm::TargetMachine& machine, const Options& options) {
            if (!options.optimization) return;
            llvm::LoopAnalysisManager loops;
            llvm::FunctionAnalysisManager functions;
            llvm::CGSCCAnalysisManager callGraph;
            llvm::ModuleAnalysisManager modules;
            llvm::PassBuilder builder(module.getContext(), &machine);
            builder.registerModuleAnalyses(modules);
            builder.registerCGSCCAnalyses(callGraph);
            builder.registerFunctionAnalyses(functions);
            builder.registerLoopAnalyses(loops);
            builder.crossRegisterProxies(loops, functions, callGraph, modules);
            if (options.size)
                for (auto& function : module)
                    if (!function.isDeclaration()) {
                        function.addFnAttr(llvm::Attribute::OptimizeForSize);
                        if (options.optimization == 3) function.addFnAttr(llvm::Attribute::MinSize);
                    }
            auto level = options.optimization == 1 ?
                llvm::OptimizationLevel::O1
                : options.optimization == 2 ?
                    llvm::OptimizationLevel::O2
                    : llvm::OptimizationLevel::O3;
            builder.buildPerModuleDefaultPipeline(level).run(module, modules);
        }

        inline void publish(llvm::StringRef bytes, const std::filesystem::path& destination) {
            auto name = utf8(destination);
            auto temporary = llvm::sys::fs::TempFile::create(name + ".%%%%%%.tmp");
            if (!temporary) throw std::runtime_error(llvm::toString(temporary.takeError()));
            llvm::raw_fd_ostream stream(temporary->FD, false);
            stream << bytes;
            stream.flush();
            if (stream.has_error()) {
                auto error = stream.error();
                stream.clear_error();
                llvm::consumeError(temporary->discard());
                throw std::system_error(error, name);
            }
            if (auto error = temporary->keep(name)) throw std::runtime_error(llvm::toString(std::move(error)));
        }

        inline void link(llvm::StringRef object, const std::filesystem::path& destination, const Options& options, std::ostream& errors) {
            llvm::SmallString<128> directory;
            if (auto error = llvm::sys::fs::createUniqueDirectory("aoo", directory)) throw std::system_error(error);
            auto folder = std::filesystem::path(std::u8string(directory.begin(), directory.end()));
            struct Cleanup {
                std::filesystem::path path;
                inline ~Cleanup() {
                    std::error_code error;
                    std::filesystem::remove_all(path, error);
                }
            } cleanup{folder};
            auto obj = folder / "program.obj", exe = folder / "program.exe";
            publish(object, obj);
            auto input = utf8(obj), output = "/out:" + utf8(exe);
            const bool dynamic = options.crt == CRuntime::Dynamic;
            std::vector<std::string> arguments{
                "lld-link",
                "/verbose",
                "/machine:x64",
                "/opt:noicf",
                "/OPT:REF",
                options.subsystem == WindowsSubsystem::Console ? "/subsystem:console" : "/subsystem:windows",
                "/entry:mainCRTStartup",
                dynamic ? "/defaultlib:msvcrt" : "/defaultlib:libcmt",
                dynamic ? "/defaultlib:vcruntime" : "/defaultlib:libvcruntime",
                dynamic ? "/defaultlib:ucrt" : "/defaultlib:libucrt",
                "/defaultlib:kernel32",
                output,
                input
            };
            for (const auto& path : options.libraryPaths) arguments.push_back("/libpath:" + path);
            for (const auto& path : options.objects) arguments.push_back(utf8(std::filesystem::absolute(path)));
            for (const auto& name : options.libraries) arguments.push_back(name + ".lib");
            std::vector<const char*> args;
            for (const auto& argument : arguments) args.push_back(argument.c_str());
            std::string diagnostics;
            llvm::raw_string_ostream log(diagnostics);
            auto result = lld::lldMain(args, log, log, {{lld::WinLink, &lld::coff::link}});
            bool promoted = false;
            auto messages = reportLinkDiagnostics(diagnostics, options.crt, errors, options.warnings, promoted);
            if (result.retCode) throw std::runtime_error("COFF link failed (requires MSVC and Windows SDK libraries):\n" + messages);
            if (promoted) throw std::runtime_error("COFF link failed because warnings are treated as errors.");
            auto image = llvm::MemoryBuffer::getFile(utf8(exe), false);
            if (!image) throw std::system_error(image.getError());
            publish((*image)->getBuffer(), destination);
        }
    } // namespace detail

    // The initial target is x86_64-windows-msvc. Output files are published
    // only after emission and (for executables) successful linking.
    inline bool emit(
        const Frontend::MIR::Program& program,
        const Frontend::TypeTable& types,
        const Frontend::SourceManager& sources,
        const CNativeDeclarations& native,
        const Outputs& outputs,
        const Options& options,
        std::ostream& dump,
        std::ostream& errors
    ) {
        try {
            LLVMInitializeX86TargetInfo();
            LLVMInitializeX86Target();
            LLVMInitializeX86TargetMC();
            LLVMInitializeX86AsmPrinter();
            LLVMInitializeX86AsmParser();
            llvm::Triple triple("x86_64-pc-windows-msvc");
            std::string error;
            auto target = llvm::TargetRegistry::lookupTarget(triple, error);
            if (!target) throw std::runtime_error(error);
            auto level = static_cast<llvm::CodeGenOptLevel>(options.optimization);
            llvm::TargetOptions targetOptions;
            targetOptions.FunctionSections = true;
            targetOptions.DataSections = true;
            std::unique_ptr<llvm::TargetMachine> machine(target->createTargetMachine(triple, "x86-64", "", targetOptions, std::nullopt, std::nullopt, level));
            if (!machine) throw std::runtime_error("could not create x86-64 target");
            llvm::LLVMContext context;
            llvm::Module module("aoo", context);
            module.setTargetTriple(triple);
            module.setDataLayout(machine->createDataLayout());
            CABI cABI(native, module, types);
            Emitter(program, types, sources, module, cABI).run(outputs.executable.has_value());
            cABI.link();
            // Imported bridge definitions need external names until the Clang modules have been linked.
            std::set<std::string> exported{"main"};
            for (const auto& fn : program.functions) if (fn.cExport) exported.insert(fn.name);
            llvm::internalizeModule(module, [&](const llvm::GlobalValue& value) { return exported.contains(value.getName().str()); });
            detail::verify(module);
            detail::optimize(module, *machine, options);
            detail::verify(module);
            auto write = [&](llvm::StringRef bytes, const std::filesystem::path& path) {
                if (path.empty()) dump.write(bytes.data(), bytes.size());
                else detail::publish(bytes, path);
            };
            if (outputs.ir) {
                llvm::SmallVector<char, 0> bytes;
                llvm::raw_svector_ostream stream(bytes);
                module.print(stream, nullptr);
                write(stream.str(), *outputs.ir);
            }
            auto generate = [&](llvm::Module& input, llvm::CodeGenFileType format) {
                llvm::SmallVector<char, 0> bytes;
                llvm::raw_svector_ostream stream(bytes);
                llvm::legacy::PassManager passes;
                if (machine->addPassesToEmitFile(passes, stream, nullptr, format)) throw std::runtime_error("target cannot emit requested format");
                passes.run(input);
                return bytes;
            };
            if (outputs.assembly) {
                // Machine passes mutate IR. Preserve the optimized module when object emission follows.
                auto copy = outputs.object || outputs.executable ? llvm::CloneModule(module) : nullptr;
                const auto bytes = generate(copy ? *copy : module, llvm::CodeGenFileType::AssemblyFile);
                write({bytes.data(), bytes.size()}, *outputs.assembly);
            }
            if (outputs.object || outputs.executable) {
                const auto bytes = generate(module, llvm::CodeGenFileType::ObjectFile);
                const llvm::StringRef object(bytes.data(), bytes.size());
                if (outputs.object) write(object, *outputs.object);
                if (outputs.executable) detail::link(object, *outputs.executable, options, errors);
            }
            return true;
        } catch (const std::exception& error) {
            errors << "error: " << error.what() << '\n';
            return false;
        }
    }
} // namespace AOO::Backend