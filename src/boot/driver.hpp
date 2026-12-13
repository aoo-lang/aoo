#pragma once

#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <CLI/CLI.hpp>
#include <llvm/Support/FileSystem.h>
#ifdef _WIN32
    #include <windows.h>
#endif

#include "AnalysisSession.hpp"
#include "CommandLine.hpp"
#include "StageOutputs.hpp"
#include "backend/backend.hpp"
#include "debug/ASTWriter.hpp"
#include "debug/MIRWriter.hpp"
#include "debug/NamesWriter.hpp"
#include "debug/TypesWriter.hpp"
#include "debug/dump.hpp"
#include "lsp/Server.hpp"

namespace AOO::Boot {
    inline void reportDiagnostic(const AnalysisSession& session, const Diagnostic& diagnostic) {
        const auto& source = session.sources.file(diagnostic.range.file);
        const auto location = source.location(diagnostic.range.begin);
        const auto end = source.location(diagnostic.range.end);
        if (const auto* header = session.imports.origin(diagnostic.range)) std::cerr << header->spelling();
        else {
            std::cerr << source.path() << ':' << location.line << ':' << location.column;
            if (end.line != location.line) std::cerr << '-' << end.line << ':' << end.column;
        }
        std::cerr << (diagnostic.severity == DiagnosticSeverity::Error ? ": error[" : ": warning[") << diagnostic.code << "]: " << session.message(diagnostic) << '\n';
    }

    inline void writeStages(const AnalysisSession& session, StageOutputs& outputs) {
        for (const auto& file : session.syntax) {
            if (outputs.paths.contains(Stage::Token))
                for (const auto& token : file.lexed.tokens) Debug::writeToken(outputs.stream(Stage::Token), file.source, token);
            if (outputs.paths.contains(Stage::CST)) Debug::writeCST(outputs.stream(Stage::CST), file.source, file.parsed);
            if (file.local) Debug::ASTWriter{outputs.stream(Stage::AST)}.write(file.source, file.local->ast, file.local->names);
        }
        for (const auto& file : session.program) {
            if (session.imports.translatedFiles.contains(file.ast.file)) continue;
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
        session.forEachDiagnostic(
            [&](const Diagnostic& diagnostic) { reportDiagnostic(session, diagnostic); },
            [&] { std::cerr << session.headerDiagnostics.text; }
        );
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
                {options.optimization, options.preference == "size", session.paths.objects, options.libraryPaths, options.libraries},
                std::cout,
                std::cerr
            );
        }
        return outputs.finish() && !failed ? 0 : 1;
    }

    inline int run(int argc, char** argv) {
#ifdef _WIN32
        SetConsoleOutputCP(CP_UTF8);
#endif
        CommandLine options;
        CLI::App app{"The AOO compiler"};
        const auto* outputOption = options.configure(app);
        try {
            const auto executable = SourceInputs::filesystemPath(llvm::sys::fs::getMainExecutable(argv[0], reinterpret_cast<void*>(&run)));
            if (argc > 1 && std::string_view(argv[1]) == "lsp") {
                if (argc == 2 || (argc == 3 && std::string_view(argv[2]) == "--stdio")) return LSP::Server(executable).run();
                const bool help = argc == 3 && (std::string_view(argv[2]) == "-h" || std::string_view(argv[2]) == "--help");
                (help ? std::cout : std::cerr) << "Usage: aoo lsp [--stdio]\n";
                return help ? 0 : 1;
            }
            app.parse(argc, app.ensure_utf8(argv));
            return compile(options, static_cast<bool>(*outputOption), executable);
        } catch (const CLI::ParseError& error) {
            return app.exit(error);
        } catch (const std::exception& error) {
            std::cerr << "error: " << error.what() << '\n';
            return 1;
        }
    }
} // namespace AOO::Boot