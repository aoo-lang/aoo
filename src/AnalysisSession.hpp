#pragma once

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <llvm/ADT/STLFunctionalExtras.h>

#include "boot/SourceInputs.hpp"
#include "boot/cHeaders.hpp"
#include "frontend.hpp"

namespace AOO::Boot {
    // One snapshot owns all the storage referenced by its syntax, name index
    // and Clang declarations. Edits replace inputs before the next snapshot.
    struct AnalysisSession {
        // The AST output numbers symbols separately in each file. Name
        // resolution uses a shared interner for the entire program.
        struct LocalAST {
            Interner names;
            AST ast;
        };

        struct Syntax {
            const SourceFile& source;
            LexResult lexed;
            ParseResult parsed;
            std::unique_ptr<LocalAST> local;
        };

        static inline const SourceOverrides noEdits{};
        SourceInputs paths;
        SourceManager sources;
        std::vector<const SourceFile*> inputs;
        std::vector<Syntax> syntax;
        Interner names;
        std::vector<ProgramFile> program;
        HeaderDiagnostics headerDiagnostics;
        std::vector<std::shared_ptr<HeaderParse>> headers;
        std::vector<std::shared_ptr<const HeaderDependencies>> headerDependencies;
        CImports imports;
        Backend::CNativeDeclarations cNative;
        ModuleGraph graph;
        std::optional<NameIndex> index;
        std::map<FileID, FileNames> resolved;
        Documentation documentation;
        ProgramTypes types;
        MIR::Program mir;
        std::optional<GenericDefinitions> genericDefinitions;
        MIR::Program definitionMIR;
        bool failed = false;

        inline AnalysisSession(
            const AnalysisOptions& options,
            const std::filesystem::path& executable,
            SourceInputs files,
            const SourceOverrides& edits = noEdits,
            HeaderCache* headerCache = nullptr,
            PathIdentities* identities = nullptr,
            llvm::function_ref<void()> check = {},
            llvm::function_ref<void(const SourceFile&, const std::filesystem::path*)> loaded = {}
        ) :
            paths(std::move(files)),
            options(options),
            executable(executable),
            edits(edits),
            headerCache(headerCache) {
            if (options.literals.empty() && paths.files.empty()) {
                if (paths.errors.empty()) paths.errors.push_back({{}, "no input file or literal code specified"});
                failed = true;
                return;
            }
            const auto explicitCount = paths.files.size();
            if (!options.noStd) {
                auto root = executable.parent_path().parent_path() / "lib/aoo/std";
                std::error_code error;
                if (!std::filesystem::is_directory(root, error)) root = std::filesystem::path(__FILE__).parent_path().parent_path() / "std";
                if (std::filesystem::is_directory(root, error)) paths.addDirectory(root, options.target, identities, check);
            }
            if (!options.literals.empty()) {
                std::string code = options.literals.front();
                for (std::size_t i = 1; i < options.literals.size(); ++i) code += '\n' + options.literals[i];
                inputs.push_back(&sources.add("<literal-code>", std::move(code)));
                if (loaded) loaded(*inputs.back(), nullptr);
            }
            for (std::size_t i = 0; i < paths.files.size(); ++i) {
                if (check) check();
                const auto& path = paths.files[i];
                std::error_code error;
                const SourceFile* source = nullptr;
                if (auto* text = edits.find(path, identities)) source = &sources.add(SourceInputs::utf8(path), *text);
                else if (identities ? identities->get(path).regular() : std::filesystem::is_regular_file(path, error)) source = sources.load(path);
                if (!source) {
                    paths.errors.push_back({path, "could not read source file"});
                    continue;
                }
                if (paths.standardFiles.contains(i)) {
                    // Excluding a shipped module still leaves explicitly supplied files as ordinary inputs.
                    if (options.excludedModules.empty() || !excluded(*source)) standardFiles.insert(source->id());
                    else if (i >= explicitCount) continue;
                }
                inputs.push_back(source);
                if (loaded) loaded(*source, &path);
            }
            failed = !paths.errors.empty() || inputs.empty();
        }

        inline void analyze(Stage last, bool localAST = false, bool editorHints = false, llvm::function_ref<void(const char*)> phase = {}) {
            if (phase) phase("parse and lower AST");
            for (const auto* source : inputs) {
                auto& file = syntax.emplace_back(Syntax{*source, lex(*source), {}, {}});
                if (last == Stage::Token) continue;
                file.parsed = parse(*source, file.lexed);
                if (last == Stage::CST) continue;
                if (last == Stage::AST || localAST) {
                    file.local = std::make_unique<LocalAST>();
                    file.local->ast = lowerAST(*source, file.lexed, file.parsed, file.local->names);
                }
                if (last == Stage::AST) continue;
                auto& unit = program.emplace_back(ProgramFile{lowerAST(*source, file.lexed, file.parsed, names), {}, source->path()});
                for (const auto& diagnostic : file.lexed.diagnostics)
                    if (diagnostic.severity == DiagnosticSeverity::Error) unit.syntaxErrors.push_back(diagnostic.range);
                for (const auto& diagnostic : file.parsed.diagnostics)
                    if (diagnostic.severity == DiagnosticSeverity::Error && diagnostic.code != "parse.hole") unit.syntaxErrors.push_back(diagnostic.range);
            }
            if (last > Stage::AST && !program.empty()) {
                if (!paths.headers.empty() || !paths.standardHeaders.empty()) {
                    if (phase) phase("C headers");
                    importHeaders();
                }
                if (phase) phase("modules and names");
                graph = resolveModules(program, names, &imports);
                index.emplace(graph, program, imports);
                for (const auto& file : program)
                    resolved.emplace(file.ast.file, resolveNames(file, *index, names));
                std::optional<DocumentationResolver> docs;
                for (const auto& file : syntax) {
                    if (file.lexed.documentation.empty()) continue;
                    if (!docs) docs.emplace(documentation, *index, resolved, names);
                    docs->collect(file.source, file.lexed);
                }
                if (last >= Stage::Types) {
                    if (phase) phase("types");
                    auto* definitions = editorHints ? &genericDefinitions.emplace() : nullptr;
                    types = checkTypes(*index, resolved, names, options.instantiationDepth, definitions);
                    for (auto& [file, result] : resolved)
                        std::erase_if(result.diagnostics, [&](const Diagnostic& d) { return types.discarded(d.range); });
                    if (last >= Stage::MIR && !types.stopped) {
                        if (phase) phase("MIR");
                        const MIR::Options options{.checkWrappable = !this->options.unchecked, .recordImplicitCopies = editorHints};
                        mir = lowerMIR(*index, resolved, names, types, options);
                        if (definitions && !definitions->bodies.empty())
                            definitionMIR = MIR::lower(*index, resolved, names, definitions->types, options, definitions->bodies);
                    }
                }
            }
            if (phase) phase("compiler diagnostics");
            auto check = [&](const Diagnostic& item) { failed |= item.severity == DiagnosticSeverity::Error; };
            forEachDiagnostic(check, [] {});
            if (!failed && last >= Stage::IR && cNative.units.empty() && !mir.cClosures.empty()) {
                auto parsed = loadHeaders({}, {}, {});
                if (!parsed->unit) failed = true;
                else {
                    cNative.units.emplace(0, parsed->unit.get());
                    headers.push_back(std::move(parsed));
                }
            }
        }

        template <typename Report, typename ReportHeaders>
        inline void forEachDiagnostic(Report report, ReportHeaders reportHeaders) const {
            for (const auto& file : syntax) {
                for (const auto& d : file.lexed.diagnostics) report(d);
                for (const auto& d : file.parsed.diagnostics) report(d);
            }
            reportHeaders();
            for (const auto& d : graph.diagnostics) report(d);
            for (const auto& file : program) {
                if (auto it = resolved.find(file.ast.file); it != resolved.end())
                    for (const auto& d : it->second.diagnostics) report(d);
            }
            for (const auto& d : documentation.diagnostics) report(d);
            for (const auto& d : types.diagnostics) report(d);
            for (const auto& d : mir.diagnostics) report(d);
        }

        inline std::string relatedMessage(const DiagnosticRelated& note) const {
            const auto* at = std::get_if<SourceRange>(&note.location);
            if (!at || !note.includeSource) return note.message;
            const auto text = sources.file(at->file).bytes().substr(at->begin, at->end - at->begin);
            return note.message + " " + diagnosticCode(text);
        }

    private:
        const AnalysisOptions& options;
        const std::filesystem::path& executable;
        const SourceOverrides& edits;
        HeaderCache* headerCache;
        std::set<FileID> standardFiles;

        inline bool excluded(const SourceFile& source) const {
            const auto tokens = lex(source);
            const auto tree = parse(source, tokens);
            Interner symbols;
            const auto ast = lowerAST(source, tokens, tree, symbols);
            std::string module;
            if (ast.module)
                for (const auto& segment : ast.module->segments) {
                    if (!module.empty()) module += ":";
                    module += symbols.text(segment.symbol);
                }
            return std::ranges::find(options.excludedModules, module) != options.excludedModules.end();
        }

        inline std::shared_ptr<HeaderParse> loadHeaders(const std::vector<std::filesystem::path>& files,
            const std::vector<std::string>& includePaths, const std::vector<std::string>& definitions) {
            auto parsed = parseHeaders(files, includePaths, definitions, "x86_64-pc-windows-msvc", executable, edits, headerCache);
            headerDiagnostics.items.insert(headerDiagnostics.items.end(), parsed->diagnostics.items.begin(), parsed->diagnostics.items.end());
            headerDiagnostics.text += parsed->diagnostics.text;
            if (parsed->dependencies) headerDependencies.push_back(parsed->dependencies);
            return parsed;
        }

        inline void importHeaders() {
            const auto preliminary = resolveModules(program, names, nullptr);
            std::set<std::size_t> standardModules;
            for (auto file : standardFiles) standardModules.insert(preliminary.files.at(file).module.index);
            std::set<std::string> commonNames, standardNames;
            for (const auto& [file, scope] : preliminary.files) {
                const bool ownHeaders = !paths.standardHeaders.empty() && standardModules.contains(scope.module.index);
                if (ownHeaders) imports.standardScope.insert(file);
                for (const auto& [site, use] : scope.uses)
                    if (use.target && std::holds_alternative<CDeclaration>(*use.target))
                        (ownHeaders ? standardNames : commonNames).insert(std::string(names.text(use.name.symbol)));
            }
            auto load = [&](const auto& files, const auto& requested, CNamespace& table) {
                if (files.empty()) return;
                auto parsed = loadHeaders(files, options.includePaths, options.definitions);
                if (!parsed->unit) {
                    failed = true;
                    return;
                }
                auto& unit = *parsed->unit;
                HeaderTranslator(unit.getASTContext()).append(requested, table, imports, cNative, unit, sources, names, program);
                headers.push_back(std::move(parsed));
            };
            load(paths.headers, commonNames, imports.common);
            if (!imports.standardScope.empty()) {
                auto files = paths.headers;
                files.insert(files.end(), paths.standardHeaders.begin(), paths.standardHeaders.end());
                load(files, standardNames, imports.standard);
            }
        }
    };
} // namespace AOO::Boot