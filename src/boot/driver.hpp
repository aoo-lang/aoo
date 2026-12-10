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
#include "backend/backend.hpp"
#include "debug/ASTWriter.hpp"
#include "debug/MIRWriter.hpp"
#include "debug/NamesWriter.hpp"
#include "debug/TypesWriter.hpp"
#include "debug/dump.hpp"
#include "frontend.hpp"

namespace AOO::Boot {
    inline std::filesystem::path filesystemPath(std::string_view path) {
        return std::filesystem::path(std::u8string(path.begin(), path.end()));
    }

    inline bool reportDiagnostic(const SourceManager& sources, const Diagnostic& diagnostic) {
        const auto& diagnosticSource = sources.file(diagnostic.range.file);
        const auto location = diagnosticSource.location(diagnostic.range.begin);
        const auto end = diagnosticSource.location(diagnostic.range.end);
        std::cerr << diagnosticSource.path() << ':' << location.line << ':' << location.column;
        if (end.line != location.line) std::cerr << '-' << end.line << ':' << end.column;
        std::cerr << (diagnostic.severity == DiagnosticSeverity::Error ? ": error[" : ": warning[") << diagnostic.code << "]: " << diagnostic.message;
        if (diagnostic.previous) {
            const auto& file = sources.file(diagnostic.previous->file);
            const auto previous = file.location(diagnostic.previous->begin);
            std::cerr << " Previous binding at " << file.path() << ':' << previous.line << ':' << previous.column << '.';
        }
        std::cerr << '\n';
        return diagnostic.severity == DiagnosticSeverity::Error;
    }

    inline int run(int argc, char** argv) {
#ifdef _WIN32
        SetConsoleOutputCP(CP_UTF8);
#endif
        CLI::App app{"The AOO compiler"};
        app.allow_windows_style_options(false);
        const auto formatter = app.get_formatter();
        formatter->long_option_alignment_ratio(2.0f / static_cast<float>(formatter->get_column_width()));
        app.set_version_flag("-v,--version", "0.0.1");
        app.set_help_flag("-h,--help");
        app.set_help_all_flag();

        std::vector<std::string> includeFiles;
        app.add_option("-i,--include", includeFiles, "Check an additional source file.")->type_name("FILE")->expected(1)->allow_extra_args(false)->take_all();
        std::vector<std::string> includePaths;
        app.add_option("-l,--include-path", includePaths, "Add all .aoo files under a directory recursively.")->type_name("DIR")->expected(1)->allow_extra_args(false)->take_all();

        std::string outputPath, target = "x86_64-windows-msvc", preference = "speed";
        unsigned optimization = 0;
        bool object = false, unchecked = false;
        auto* outputOption = app.add_option("-o,--output", outputPath, "Write a Windows executable or a COFF object file.")->type_name("FILE");
        auto* compileOnly = app.add_flag("-c", object, "Emit a COFF object. The default name uses the first input stem.");
        app.add_option("--target", target, "Target platform.")->check(CLI::IsMember({"x86_64-windows-msvc", "x86_64-pc-windows-msvc"}));
        app.add_option("-O", optimization, "Optimization level (0 through 3).")->check(CLI::Range(0u, 3u));
        app.add_option("--optimize-for", preference, "Optimize for speed or size.")->check(CLI::IsMember({"speed", "size"}));
        app.add_flag("--no-wrappable-checks", unchecked, "Use wrapping arithmetic for runtime wrappable operations.");

        std::string dumpKind;
        auto* dump = app.add_option("--dump", dumpKind, "Dump tokens, syntax, names, types or MIR as JSON Lines, or LLVM IR or target assembly as text.");
        dump->type_name("KIND")->check(CLI::IsMember({"token", "cst", "ast", "names", "types", "mir", "ir", "asm"}));
        dump->excludes(outputOption)->excludes(compileOnly);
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

        const bool nativeDump = dumpKind == "ir" || dumpKind == "asm";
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
        std::filesystem::path destination;
        if (*dumpTo || *outputOption) destination = filesystemPath(*dumpTo ? dumpPath : outputPath);
        else if (object) destination = *literal ? "a.obj" : paths.files.front().filename().replace_extension(".obj");
        if (!destination.empty()) {
            for (const auto& input : paths.files) {
                std::error_code error;
                if (destination == input || std::filesystem::equivalent(destination, input, error)) {
                    std::cerr << SourceInputs::utf8(destination) << ": error: output file is also a source input\n";
                    return 1;
                }
            }
        }
        if (*dumpTo && !nativeDump) {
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
            for (const auto& diagnostic : lexed.diagnostics) failed |= reportDiagnostic(sources, diagnostic);

            if (dumpKind == "token") {
                for (const auto& token : lexed.tokens) Debug::writeToken(*output, *source, token);
                continue;
            }

            const auto parsed = parse(*source, lexed);
            for (const auto& diagnostic : parsed.diagnostics) failed |= reportDiagnostic(sources, diagnostic);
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
            for (const auto& diagnostic : lexed.diagnostics)
                if (diagnostic.severity == DiagnosticSeverity::Error) file.syntaxErrors.push_back(diagnostic.range);
            for (const auto& diagnostic : parsed.diagnostics)
                if (diagnostic.severity == DiagnosticSeverity::Error && diagnostic.code != "parse.hole") file.syntaxErrors.push_back(diagnostic.range);
        }

        if (!program.empty()) {
            const auto graph = resolveModules(program, programNames);
            for (const auto& diagnostic : graph.diagnostics) failed |= reportDiagnostic(sources, diagnostic);
            const NameIndex index(graph, program);
            std::map<FileID, FileNames> resolved;
            for (const auto& file : program) {
                const auto& names = resolved.emplace(file.ast.file, resolveNames(file, index, programNames)).first->second;
                for (const auto& diagnostic : names.diagnostics) failed |= reportDiagnostic(sources, diagnostic);
                if (dumpKind == "names") Debug::NamesWriter{*output}.write(sources.file(file.ast.file), names, programNames);
            }
            if (dumpKind.empty() || dumpKind == "types" || dumpKind == "mir" || nativeDump) {
                const auto types = checkTypes(index, resolved, programNames);
                for (const auto& diagnostic : types.diagnostics) failed |= reportDiagnostic(sources, diagnostic);
                if (dumpKind == "types")
                    for (const auto& file : program) Debug::TypesWriter{*output}.write(sources.file(file.ast.file), file.ast, types, programNames);
                else {
                    const auto mir = lowerMIR(index, resolved, programNames, types, {.checkWrappable = !unchecked});
                    for (const auto& diagnostic : mir.diagnostics) failed |= reportDiagnostic(sources, diagnostic);
                    if (dumpKind == "mir") for (const auto& fn : mir.functions)
                        Debug::MIRWriter{*output, types.table}.write(sources.file(fn.source.file), fn);
                    if (!failed && (object || *outputOption || nativeDump)) {
                        const auto mode = nativeDump ? (dumpKind == "ir" ? Backend::Output::IR : Backend::Output::Assembly)
                            : object ? Backend::Output::Object : Backend::Output::Executable;
                        failed = !Backend::emit(mir, types.table, sources, {mode, destination, optimization, preference == "size"}, std::cout, std::cerr);
                    }
                }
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