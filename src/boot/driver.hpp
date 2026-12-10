#pragma once

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <CLI/CLI.hpp>
#ifdef _WIN32
    #include <windows.h>
#endif

#include "SourceInputs.hpp"
#include "debug/ASTWriter.hpp"
#include "debug/NamesWriter.hpp"
#include "debug/TypesWriter.hpp"
#include "debug/dump.hpp"
#include "frontend.hpp"

namespace AOO::Boot {
    inline std::filesystem::path filesystemPath(std::string_view path) {
        return std::filesystem::path(std::u8string(path.begin(), path.end()));
    }

    inline void reportDiagnostic(const SourceManager& sources, const Diagnostic& diagnostic) {
        const auto& diagnosticSource = sources.file(diagnostic.range.file);
        const auto location = diagnosticSource.location(diagnostic.range.begin);
        const auto end = diagnosticSource.location(diagnostic.range.end);
        std::cerr << diagnosticSource.path() << ':' << location.line << ':' << location.column;
        if (end.line != location.line) std::cerr << '-' << end.line << ':' << end.column;
        std::cerr << ": error[" << diagnostic.code << "]: " << diagnostic.message;
        if (diagnostic.previous) {
            const auto& file = sources.file(diagnostic.previous->file);
            const auto previous = file.location(diagnostic.previous->begin);
            std::cerr << " Previous binding at " << file.path() << ':' << previous.line << ':' << previous.column << '.';
        }
        std::cerr << '\n';
    }

    inline int run(int argc, char** argv) {
#ifdef _WIN32
        SetConsoleOutputCP(CP_UTF8);
#endif
        CLI::App app{"The AOO compiler"};
        app.allow_windows_style_options(false);
        app.set_version_flag("-v,--version", "0.0.1");
        app.set_help_flag("-h,--help");
        app.set_help_all_flag();

        std::vector<std::string> includeFiles;
        app.add_option("-I,--include", includeFiles, "Check an additional source file.")->type_name("FILE")->expected(1)->allow_extra_args(false)->take_all();
        std::vector<std::string> includePaths;
        app.add_option("-L,--include-path", includePaths, "Add all .aoo files under a directory recursively.")->type_name("DIR")->expected(1)->allow_extra_args(false)->take_all();

        std::string dumpKind;
        auto* dump = app.add_option("--dump", dumpKind, "Write tokens, concrete or abstract syntax trees, resolved names, or semantic types as JSON Lines. IR and assembly dumps are unavailable.");
        dump->type_name("KIND")->check(CLI::IsMember({"token", "cst", "ast", "names", "types", "ir", "asm"}));
        std::string dumpPath;
        auto* dumpTo = app.add_option("--dump-to", dumpPath, "Write the dump to a file. Defaults to stdout.");
        dumpTo->type_name("FILE")->needs(dump);

        std::string literalCode;
        const auto* literal = app.add_option("--literal-code", literalCode, "Check the supplied source text.")->type_name("CODE");
        std::vector<std::string> inputFiles;
        app.add_option("files", inputFiles, "Source files to check.")->type_name("FILE");

        try {
            app.parse(argc, app.ensure_utf8(argv));
        } catch (const CLI::ParseError& error) {
            return app.exit(error);
        }

        if (*dump && (dumpKind == "ir" || dumpKind == "asm")) {
            std::cerr << "error: dump mode '" << dumpKind << "' is unavailable\n";
            return 1;
        }
        SourceInputs paths;
        for (const auto& path : inputFiles) paths.addFile(filesystemPath(path));
        for (const auto& path : includeFiles) paths.addFile(filesystemPath(path));
        for (const auto& path : includePaths) paths.addDirectory(filesystemPath(path));
        if (!*literal && paths.files.empty()) {
            if (paths.failed) return 1;
            std::cerr << "error: no input file or literal code specified\n";
            return 1;
        }

        AOO::SourceManager sources;
        std::vector<const AOO::SourceFile*> inputs;
        if (*literal) inputs.push_back(&sources.add("<literal-code>", std::move(literalCode)));
        bool failed = paths.failed;
        for (const auto& path : paths.files) {
            std::error_code error;
            const auto* source = std::filesystem::is_regular_file(path, error) ? sources.load(path) : nullptr;
            if (source) inputs.push_back(source);
            else {
                std::cerr << SourceInputs::utf8(path) << ": error: could not read source file\n";
                failed = true;
            }
        }
        if (inputs.empty()) return 1;

        std::ofstream dumpFile;
        std::ostream* output = nullptr;
        if (*dumpTo) {
            const auto destination = filesystemPath(dumpPath);
            for (const auto& input : paths.files) {
                std::error_code error;
                if (destination == input || std::filesystem::equivalent(destination, input, error)) {
                    std::cerr << dumpPath << ": error: dump file is also a source input\n";
                    return 1;
                }
            }
            dumpFile.open(destination, std::ios::binary);
            if (!dumpFile) {
                std::cerr << dumpPath << ": error: could not open dump file\n";
                return 1;
            }
            output = &dumpFile;
        }
        else if (*dump) {
            output = &std::cout;
        }

        Interner programNames;
        std::vector<ProgramFile> program;
        for (const auto* source : inputs) {
            const auto lexed = lex(*source);
            for (const auto& diagnostic : lexed.diagnostics) reportDiagnostic(sources, diagnostic);
            failed |= !lexed.diagnostics.empty();

            if (dumpKind == "token") {
                for (const auto& token : lexed.tokens) Debug::writeToken(*output, *source, token);
                continue;
            }

            const auto parsed = parse(*source, lexed);
            for (const auto& diagnostic : parsed.diagnostics) reportDiagnostic(sources, diagnostic);
            failed |= !parsed.diagnostics.empty();
            if (dumpKind == "cst") {
                Debug::writeCST(*output, *source, parsed);
                continue;
            }

            if (dumpKind == "ast") {
                Interner names;
                const auto ast = lowerAST(*source, lexed, parsed, names);
                Debug::ASTWriter{*output}.write(*source, ast, names);
                continue;
            }
            auto& file = program.emplace_back(ProgramFile{lowerAST(*source, lexed, parsed, programNames), {}});
            for (const auto& diagnostic : lexed.diagnostics) file.syntaxErrors.push_back(diagnostic.range);
            for (const auto& diagnostic : parsed.diagnostics)
                if (diagnostic.code != "parse.hole") file.syntaxErrors.push_back(diagnostic.range);
        }

        if (!program.empty()) {
            const auto graph = resolveModules(program, programNames);
            for (const auto& diagnostic : graph.diagnostics) reportDiagnostic(sources, diagnostic);
            failed |= !graph.diagnostics.empty();
            const NameIndex index(graph, program);
            std::map<FileID, FileNames> resolved;
            for (const auto& file : program) {
                const auto& names = resolved.emplace(file.ast.file, resolveNames(file, index, programNames)).first->second;
                for (const auto& diagnostic : names.diagnostics) reportDiagnostic(sources, diagnostic);
                failed |= !names.diagnostics.empty();
                if (dumpKind == "names") Debug::NamesWriter{*output}.write(sources.file(file.ast.file), names, programNames);
            }
            if (dumpKind.empty() || dumpKind == "types") {
                const auto types = checkTypes(index, resolved, programNames);
                for (const auto& diagnostic : types.diagnostics) reportDiagnostic(sources, diagnostic);
                failed |= !types.diagnostics.empty();
                if (dumpKind == "types")
                    for (const auto& file : program) Debug::TypesWriter{*output}.write(sources.file(file.ast.file), file.ast, types, programNames);
            }
        }

        if (dumpFile.is_open()) dumpFile.close();
        if (output) {
            output->flush();
            if (!*output) {
                std::cerr << "error: could not write dump\n";
                return 1;
            }
        }
        return failed ? 1 : 0;
    }
} // namespace AOO::Boot