#pragma once

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <CLI/CLI.hpp>
#include <llvm/Support/FileSystem.h>
#ifdef _WIN32
    #include <windows.h>
#endif

#include "StageOutputs.hpp"
#include "backend/backend.hpp"
#include "cHeaders.hpp"
#include "debug/ASTWriter.hpp"
#include "debug/MIRWriter.hpp"
#include "debug/NamesWriter.hpp"
#include "debug/TypesWriter.hpp"
#include "debug/dump.hpp"
#include "frontend.hpp"

namespace AOO::Boot {
    inline bool reportDiagnostic(const SourceManager& sources, const Diagnostic& diagnostic, const CImports* imports = nullptr) {
        const auto& diagnosticSource = sources.file(diagnostic.range.file);
        const auto location = diagnosticSource.location(diagnostic.range.begin);
        const auto end = diagnosticSource.location(diagnostic.range.end);
        if (const auto* header = imports ? imports->origin(diagnostic.range) : nullptr) std::cerr << header->spelling();
        else {
            std::cerr << diagnosticSource.path() << ':' << location.line << ':' << location.column;
            if (end.line != location.line) std::cerr << '-' << end.line << ':' << end.column;
        }
        std::cerr << (diagnostic.severity == DiagnosticSeverity::Error ? ": error[" : ": warning[") << diagnostic.code << "]: " << diagnostic.message;
        if (diagnostic.previous) {
            if (diagnostic.code == "type.declaration-condition") {
                const auto at = *diagnostic.previous;
                const auto text = sources.file(at.file).bytes().substr(at.begin, at.end - at.begin);
                std::cerr << " Condition '" << text << "' at ";
            } else std::cerr << " Previous binding at ";
            if (const auto* header = imports ? imports->origin(*diagnostic.previous) : nullptr) std::cerr << header->spelling();
            else {
                const auto& file = sources.file(diagnostic.previous->file);
                const auto previous = file.location(diagnostic.previous->begin);
                std::cerr << file.path() << ':' << previous.line << ':' << previous.column;
            }
            std::cerr << '.';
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

        std::vector<std::string> includePaths, definitions, libraryPaths, libraries, excludedModules;
        auto repeated = [&](const char* flag, auto& values, const char* description, const char* argument) {
            app.add_option(flag, values, description)->type_name(argument)->expected(1)->allow_extra_args(false)->take_all();
        };
        repeated("-I", includePaths, "Add a C header search directory.", "DIR");
        repeated("-D", definitions, "Define a C preprocessor macro.", "NAME[=VALUE]");
        repeated("-L", libraryPaths, "Add a library search directory.", "DIR");
        repeated("-l", libraries, "Link a named library.", "NAME");
        repeated("--no-std-module", excludedModules, "Omit one exact shipped module.", "MODULE");
        bool noStd = false;
        app.add_flag("--no-std", noStd, "Omit the shipped standard library.");

        std::string outputPath, target = "x86_64-windows-msvc", preference = "speed";
        unsigned optimization = 0;
        bool unchecked = false;
        const auto* outputOption = app.add_option("-o,--output", outputPath, "Write the single requested output to FILE.")->type_name("FILE")->take_last();
        app.add_option("--target", target, "Target platform.")->take_last()->check(CLI::IsMember({"x86_64-windows-msvc"}));
        app.add_option("-O", optimization, "Optimization level (0 through 3).")->take_last()->check(CLI::Range(0u, 3u));
        app.add_option("--optimize-for", preference, "Optimize for speed or size.")->take_last()->check(CLI::IsMember({"speed", "size"}));
        app.add_flag("--no-wrappable-checks", unchecked, "Use wrapping arithmetic for runtime wrappable operations.");

        std::vector<std::string> requests, literals;
        app.add_option_function<std::string>(
            "--emit",
            [&](const std::string& spec) { requests.push_back(spec); },
            "Emit token, cst, ast, names, types, mir, ir, asm, obj or exe. Repeat for multiple outputs."
        )->type_name("KIND[=PATH]")->trigger_on_parse();
        app.add_flag_callback("-c", [&] { requests.emplace_back("obj"); }, "Short for --emit obj.")->trigger_on_parse();
        repeated("--literal-code", literals, "Join source text from each occurrence with a newline.", "CODE");
        std::vector<std::string> inputFiles;
        app.add_option("files", inputFiles, "AOO files or directories, C headers, COFF objects and libraries.")->type_name("FILE");

        try {
            app.parse(argc, app.ensure_utf8(argv));
        } catch (const CLI::ParseError& error) {
            return app.exit(error);
        }

        StageOutputs outputs;
        for (const auto& spec : requests) if (!outputs.request(spec)) return 1;
        SourceInputs paths;
        for (const auto& path : inputFiles) paths.addInput(SourceInputs::filesystemPath(path));
        if (literals.empty() && paths.files.empty()) {
            if (paths.failed) return 1;
            std::cerr << "error: no input file or literal code specified\n";
            return 1;
        }

        const auto executable = SourceInputs::filesystemPath(llvm::sys::fs::getMainExecutable(argv[0], reinterpret_cast<void*>(&run)));
        if (!noStd) {
            auto root = executable.parent_path().parent_path() / "lib/aoo/std";
            std::error_code error;
            if (!std::filesystem::is_directory(root, error)) root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "std";
            if (std::filesystem::is_directory(root, error)) paths.addDirectory(root, target);
        }
        AOO::SourceManager sources;
        std::set<FileID> standardFiles;
        std::vector<const AOO::SourceFile*> inputs;
        if (!literals.empty()) {
            std::string code = std::move(literals.front());
            for (std::size_t i = 1; i < literals.size(); ++i) code += '\n' + literals[i];
            inputs.push_back(&sources.add("<literal-code>", std::move(code)));
        }
        bool failed = paths.failed;
        for (const auto& path : paths.files) {
            std::error_code error;
            const auto* source = std::filesystem::is_regular_file(path, error) ? sources.load(path) : nullptr;
            if (source) {
                if (!excludedModules.empty() && paths.standardFiles.contains(path)) {
                    const auto lexed = lex(*source);
                    const auto parsed = parse(*source, lexed);
                    Interner names;
                    const auto ast = lowerAST(*source, lexed, parsed, names);
                    std::string module;
                    if (ast.module)
                        for (const auto& segment : ast.module->segments) {
                            if (!module.empty()) module += ":";
                            module += names.text(segment.symbol);
                        }
                    if (std::ranges::find(excludedModules, module) != excludedModules.end()) continue;
                }
                if (paths.standardFiles.contains(path)) standardFiles.insert(source->id());
                inputs.push_back(source);
            }
            else {
                std::cerr << SourceInputs::utf8(path) << ": error: could not read source file\n";
                failed = true;
            }
        }
        if (inputs.empty()) return 1;

        auto first = literals.empty() ? paths.files.front() : std::filesystem::path("a");
        if (literals.empty() && !inputFiles.empty()) {
            auto input = SourceInputs::filesystemPath(inputFiles.front());
            if (std::filesystem::is_regular_file(input)) first = input;
        }
        try {
            if (!outputs.prepare(paths, first, *outputOption ? std::optional{outputPath} : std::nullopt)) return 1;
        } catch (const std::filesystem::filesystem_error& error) {
            std::cerr << "error: " << error.what() << '\n';
            return 1;
        }
        const auto last = outputs.paths.rbegin()->first;
        auto report = [&](const std::vector<Diagnostic>& diagnostics, const CImports* imports = nullptr) {
            for (const auto& diagnostic : diagnostics) failed |= reportDiagnostic(sources, diagnostic, imports);
        };
        Interner programNames;
        std::vector<ProgramFile> program;
        for (const auto* source : inputs) {
            const auto lexed = lex(*source);
            report(lexed.diagnostics);

            if (outputs.paths.contains(Stage::Token)) {
                for (const auto& token : lexed.tokens) Debug::writeToken(outputs.stream(Stage::Token), *source, token);
            }
            if (last == Stage::Token) continue;

            const auto parsed = parse(*source, lexed);
            report(parsed.diagnostics);
            if (outputs.paths.contains(Stage::CST)) {
                Debug::writeCST(outputs.stream(Stage::CST), *source, parsed);
            }
            if (last == Stage::CST) continue;

            if (outputs.paths.contains(Stage::AST)) {
                Interner names;
                const auto ast = lowerAST(*source, lexed, parsed, names);
                Debug::ASTWriter{outputs.stream(Stage::AST)}.write(*source, ast, names);
            }
            if (last == Stage::AST) continue;
            auto& file = program.emplace_back(ProgramFile{lowerAST(*source, lexed, parsed, programNames), {}});
            for (const auto& diagnostic : lexed.diagnostics)
                if (diagnostic.severity == DiagnosticSeverity::Error) file.syntaxErrors.push_back(diagnostic.range);
            for (const auto& diagnostic : parsed.diagnostics)
                if (diagnostic.severity == DiagnosticSeverity::Error && diagnostic.code != "parse.hole") file.syntaxErrors.push_back(diagnostic.range);
        }

        if (!program.empty()) {
            CImports imports;
            Backend::CNativeDeclarations cNative;
            std::vector<std::unique_ptr<clang::ASTUnit>> headers;
            if (!paths.headers.empty() || !paths.standardHeaders.empty()) {
                const auto preliminary = resolveModules(program, programNames, nullptr);
                std::set<std::size_t> standardModules;
                for (auto file : standardFiles) standardModules.insert(preliminary.files.at(file).module.index);
                std::set<std::string> commonNames, standardNames;
                for (const auto& [file, scope] : preliminary.files) {
                    const bool ownHeaders = !paths.standardHeaders.empty() && standardModules.contains(scope.module.index);
                    if (ownHeaders) imports.standardScope.insert(file);
                    for (const auto& [site, use] : scope.uses)
                        if (use.target && std::holds_alternative<CDeclaration>(*use.target))
                            (ownHeaders ? standardNames : commonNames).insert(std::string(programNames.text(use.name.symbol)));
                }
                auto load = [&](const auto& files, const auto& requested, CNamespace& table) {
                    if (files.empty()) return true;
                    auto unit = parseHeaders(files, includePaths, definitions, "x86_64-pc-windows-msvc", executable);
                    if (!unit) return false;
                    HeaderTranslator(unit->getASTContext()).append(requested, table, imports, cNative, *unit, sources, programNames, program);
                    headers.push_back(std::move(unit));
                    return true;
                };
                try {
                    failed |= !load(paths.headers, commonNames, imports.common);
                    if (!imports.standardScope.empty()) {
                        auto files = paths.headers;
                        files.insert(files.end(), paths.standardHeaders.begin(), paths.standardHeaders.end());
                        failed |= !load(files, standardNames, imports.standard);
                    }
                } catch (const std::exception& error) {
                    std::cerr << "error: " << error.what() << '\n';
                    return 1;
                }
            }
            const auto graph = resolveModules(program, programNames, &imports);
            report(graph.diagnostics, &imports);
            const NameIndex index(graph, program, imports);
            std::map<FileID, FileNames> resolved;
            for (const auto& file : program) {
                const auto& names = resolved.emplace(file.ast.file, resolveNames(file, index, programNames)).first->second;
                if (last < Stage::Types) report(names.diagnostics, &imports);
                if (outputs.paths.contains(Stage::Names) && !imports.translatedFiles.contains(file.ast.file)) Debug::NamesWriter{outputs.stream(Stage::Names), imports}.write(sources.file(file.ast.file), names, programNames);
            }
            if (last >= Stage::Types) {
                const auto types = checkTypes(index, resolved, programNames);
                for (auto& [file, names] : resolved) {
                    std::erase_if(names.diagnostics, [&](const Diagnostic& d) { return types.discarded(d.range); });
                    report(names.diagnostics, &imports);
                }
                report(types.diagnostics, &imports);
                if (outputs.paths.contains(Stage::Types)) {
                    for (const auto& file : program)
                        if (!imports.translatedFiles.contains(file.ast.file)) Debug::TypesWriter{outputs.stream(Stage::Types)}.write(sources.file(file.ast.file), file.ast, types, programNames);
                }
                if (last >= Stage::MIR) {
                    const auto mir = lowerMIR(index, resolved, programNames, types, {.checkWrappable = !unchecked});
                    report(mir.diagnostics, &imports);
                    if (outputs.paths.contains(Stage::MIR)) for (const auto& fn : mir.functions)
                        Debug::MIRWriter{outputs.stream(Stage::MIR), types.table}.write(sources.file(fn.source.file), fn);
                    if (!failed && last >= Stage::IR) {
                        if (cNative.units.empty() && !mir.cClosures.empty()) {
                            auto unit = parseHeaders({}, {}, {}, "x86_64-pc-windows-msvc", executable);
                            if (!unit) return 1;
                            cNative.units.emplace(0, unit.get());
                            headers.push_back(std::move(unit));
                        }
                        const Backend::Outputs nativeOutputs{
                            outputs.destination(Stage::IR),
                            outputs.destination(Stage::Assembly),
                            outputs.destination(Stage::Object),
                            outputs.destination(Stage::Executable)
                        };
                        failed = !Backend::emit(
                            mir,
                            types.table,
                            sources,
                            cNative,
                            nativeOutputs,
                            {optimization, preference == "size", paths.objects, libraryPaths, libraries},
                            std::cout,
                            std::cerr
                        );
                    }
                }
            }
        }

        return outputs.finish() && !failed ? 0 : 1;
    }
} // namespace AOO::Boot