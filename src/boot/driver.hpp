#pragma once

#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string_view>
#include <utility>

#include <CLI/CLI.hpp>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/thread.h>
#ifdef _WIN32
    #include <windows.h>
#endif

#include "AnalysisSession.hpp"
#include "CommandLine.hpp"
#include "Diagnostics.hpp"
#include "StageOutputs.hpp"
#include "backend/backend.hpp"
#include "debug/ASTWriter.hpp"
#include "debug/MIRWriter.hpp"
#include "debug/NamesWriter.hpp"
#include "debug/TypesWriter.hpp"
#include "debug/dump.hpp"
#include "lsp/Server.hpp"
#include "types/InstantiationLimits.hpp"

namespace AOO::Boot {
    inline void writeStages(const AnalysisSession& session, StageOutputs& outputs) {
        for (const auto& file : session.syntax) {
            if (outputs.paths.contains(Stage::Token))
                for (const auto& token : file.lexed.tokens) Debug::writeToken(outputs.stream(Stage::Token), file.source, token);
            if (outputs.paths.contains(Stage::CST)) Debug::writeCST(outputs.stream(Stage::CST), file.source, file.parsed);
            if (file.local) Debug::ASTWriter{outputs.stream(Stage::AST)}.write(file.source, file.local->ast, file.local->names);
        }
        for (const auto& file : session.program) {
            if (file.compilerProvided || session.imports.translatedFiles.contains(file.ast.file)) continue;
            const auto& source = session.sources.file(file.ast.file);
            if (outputs.paths.contains(Stage::Names))
                Debug::NamesWriter{outputs.stream(Stage::Names), session.imports}.write(source, session.resolved.at(file.ast.file), session.names);
            if (outputs.paths.contains(Stage::Types))
                Debug::TypesWriter{outputs.stream(Stage::Types)}.write(source, file.ast, session.types, session.names);
        }
        if (outputs.paths.contains(Stage::MIR))
            for (const auto& fn : session.mir.functions)
                Debug::MIRWriter{outputs.stream(Stage::MIR), session.types.table}.write(session.sources.file(fn.source.file), fn);
    }

    inline std::optional<std::size_t> standardConsoleFlush(const AnalysisSession& session) {
        Frontend::ModuleID module{0};
        for (const auto part : {"std", "internal", "console"}) {
            const auto name = session.names.find(part);
            if (!name) return {};
            const auto& children = session.graph.modules[module.index].children;
            const auto child = children.find(*name);
            if (child == children.end()) return {};
            module = child->second;
        }
        const auto name = session.names.find("flushPendingConsoleOutput");
        if (!name) return {};
        const auto binding = session.graph.modules[module.index].lookupPathStep(*name, false, true);
        const auto* item = std::get_if<Frontend::ModuleBinding>(&binding);
        const auto* declaration = item ? std::get_if<Frontend::DeclarationRef>(item) : nullptr;
        if (!declaration || !session.isStandardFile(declaration->file)) return {};

        const auto& functions = session.mir.functions;
        const auto found = std::ranges::find(functions, *declaration, &Frontend::MIR::Function::source);
        if (found == functions.end() || found->instance || found->cExport || found->generatorReturn) return {};
        const auto& table = session.types.table;
        const auto& signature = table[found->signature];
        if (signature.form != Frontend::TypeForm::Closure || !signature.captures.empty()
            || signature.parts.size() != 2 || signature.transfers != std::vector{false}) return {};
        const auto& result = table[signature.parts.front()];
        const auto& parameter = table[signature.parts.back()];
        if (result.form != Frontend::TypeForm::Primitive || result.name != "void"
            || parameter.form != Frontend::TypeForm::Primitive || parameter.name != "bool") return {};
        return static_cast<std::size_t>(found - functions.begin());
    }

    inline int compile(const CommandLine& options, bool hasOutput, const std::filesystem::path& executable) {
        StageOutputs outputs;
        for (const auto& spec : options.requests)
            if (!outputs.request(spec)) return 1;
        SourceInputs paths;
        paths.collect(options);
        AnalysisSession session(options, executable, std::move(paths));
        for (const auto& error : session.paths.errors) {
            if (!error.path.empty()) std::cerr << SourceInputs::utf8(error.path) << ": ";
            std::cerr << "error: " << error.message << '\n';
        }
        if (session.inputs.empty()) return 1;
        auto first = options.literals.empty() ? session.paths.files.front() : std::filesystem::path("a");
        if (options.literals.empty() && !options.inputFiles.empty()) {
            auto input = SourceInputs::filesystemPath(options.inputFiles.front());
            if (std::filesystem::is_regular_file(input)) first = input;
        }
        if (!outputs.prepare(session.paths, first, hasOutput ? std::optional{options.outputPath} : std::nullopt)) return 1;
        const auto last = outputs.paths.rbegin()->first;
        session.analyze(last, outputs.paths.contains(Stage::AST));
        DiagnosticWriter(std::cerr, session).write();
        writeStages(session, outputs);
        bool failed = session.failed;
        if (!failed && last >= Stage::IR) {
            const Backend::Outputs nativeOutputs{
                outputs.destination(Stage::IR),
                outputs.destination(Stage::Assembly),
                outputs.destination(Stage::Object),
                outputs.destination(Stage::Executable)
            };
            failed = !Backend::emit(
                session.mir,
                session.types.table,
                session.sources,
                session.cNative,
                nativeOutputs,
                {options.optimization, options.preference == "size", session.paths.objects, options.libraryPaths, options.libraries,
                    effectiveCRuntime(options.crt, nativeOutputs.executable ? LinkOutput::Executable : LinkOutput::None),
                    options.windowsSubsystem.value_or(WindowsSubsystem::Console), standardConsoleFlush(session)},
                std::cout,
                std::cerr
            );
        }
        return outputs.finish() && !failed ? 0 : 1;
    }

    inline int runDriver(int argc, char** argv) {
#ifdef _WIN32
        SetConsoleOutputCP(CP_UTF8);
#endif
        CommandLine options;
        CLI::App app;
        const auto* outputOption = options.configure(app);
        try {
            const auto executable = SourceInputs::filesystemPath(llvm::sys::fs::getMainExecutable(argv[0], reinterpret_cast<void*>(&runDriver)));
            if (argc > 1 && std::string_view(argv[1]) == "lsp") {
                if (argc == 2 || (argc == 3 && std::string_view(argv[2]) == "--stdio")) return LSP::Server(executable).run();
                const bool help = argc == 3 && (std::string_view(argv[2]) == "-h" || std::string_view(argv[2]) == "--help");
                (help ? std::cout : std::cerr) << "Usage: aoo lsp [--stdio]\n";
                if (help)
                    std::cout << "\nStart the AOO language server for editors.\n\nOPTIONS:\n"
                              << HelpFormatter::row("-h, --help", "Display this help and exit.", 14)
                              << HelpFormatter::row("--stdio",
                                  "Accepted for compatibility. The language server always uses standard input and output, with or without this option.", 14);
                return help ? 0 : 1;
            }
            app.parse(argc, app.ensure_utf8(argv));
            if (argc == 1) {
                std::cout << app.help();
                return 0;
            }
            return compile(options, static_cast<bool>(*outputOption), executable);
        } catch (const CLI::ParseError& error) {
            return app.exit(error);
        } catch (const std::exception& error) {
            std::cerr << "error: " << error.what() << '\n';
            return 1;
        }
    }

    inline int run(int argc, char** argv) {
        int status = 1;
        llvm::thread worker(std::optional<unsigned>{Frontend::InstantiationLimits::stackSize}, [&] {
            const char marker = 0;
            Frontend::InstantiationLimits::stackStart = reinterpret_cast<std::uintptr_t>(&marker);
            status = runDriver(argc, argv);
        });
        worker.join();
        return status;
    }
} // namespace AOO::Boot