#pragma once

#include <algorithm>
#include <cassert>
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
#include <clang/AST/PrettyPrinter.h>
#include <clang/AST/RawCommentList.h>
#include <clang/Lex/Lexer.h>

#include "boot/SourceInputs.hpp"
#include "boot/cHeaders.hpp"
#include "frontend.hpp"
#include "resolve/Documentation.hpp"
#include "WarningCodes.hpp"
#include "types/UnusedNames.hpp"

namespace AOO::Boot {
    // One snapshot owns all the storage referenced by its syntax, name index
    // and Clang declarations. Edits replace inputs before the next snapshot.
    struct AnalysisSession {
        struct Cursor {
            Frontend::FileID file;
            std::size_t offset;
            std::optional<std::string_view> cPrefix;
            bool rewritten = false;
        };
        struct CDisplay {
            std::string prototype;
            std::optional<std::vector<std::string>> parameters;
            bool variadic = false;
            std::string documentation;
        };
        // The AST output numbers symbols separately in each file. Name
        // resolution uses a shared interner for the entire program.
        struct LocalAST {
            Frontend::Interner names;
            Frontend::AST ast;
        };

        struct Syntax {
            const Frontend::SourceFile& source;
            Frontend::LexResult lexed;
            Frontend::ParseResult parsed;
            std::unique_ptr<LocalAST> local;
        };

        static inline const SourceOverrides noEdits{};
        SourceInputs paths;
        Frontend::SourceManager sources;
        std::vector<const Frontend::SourceFile*> inputs;
        std::vector<Syntax> syntax;
        Frontend::Interner names;
        std::vector<Frontend::ProgramFile> program;
        HeaderDiagnostics headerDiagnostics;
        std::vector<std::shared_ptr<HeaderParse>> headers;
        std::vector<std::shared_ptr<const HeaderDependencies>> headerDependencies;
        Frontend::CImports imports;
        Backend::CNativeDeclarations cNative;
        std::map<Backend::CNativeDeclarations::Site, CDisplay> cDisplay;
        Frontend::ModuleGraph graph;
        std::optional<Frontend::NameIndex> index;
        std::map<Frontend::FileID, Frontend::FileNames> resolved;
        Frontend::Documentation documentation;
        Frontend::ProgramTypes types;
        Frontend::MIR::Program mir;
        std::optional<Frontend::GenericDefinitions> genericDefinitions;
        Frontend::MIR::Program definitionMIR;
        bool failed = false;
        bool promoteWarnings = false;

        inline AnalysisSession(
            const AnalysisOptions& options,
            const std::filesystem::path& executable,
            SourceInputs files,
            const SourceOverrides& edits = noEdits,
            HeaderCache* headerCache = nullptr,
            PathIdentities* identities = nullptr,
            llvm::function_ref<void()> check = {},
            llvm::function_ref<void(const Frontend::SourceFile&, const std::filesystem::path*)> loaded = {}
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
                const Frontend::SourceFile* source = nullptr;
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

        inline void analyze(Stage last, bool localAST = false, bool editorHints = false, llvm::function_ref<void(const char*)> phase = {},
            llvm::function_ref<void(Stage)> ready = {}, llvm::function_ref<void()> checkpoint = {}, bool singleEditorFile = false,
            const std::set<Frontend::FileID>* openFiles = nullptr, const Cursor* cursor = nullptr, bool memoryLayouts = false) {
            promoteWarnings = !editorHints && options.warnings.asErrors;
            const bool checkUnused = !cursor && last >= Stage::Types && std::ranges::any_of(Frontend::warningCodes, [&](const auto& warning) {
                return warning.code.starts_with("unused.") && options.warnings.enabled(warning.code);
            });
            const auto crt = effectiveCRuntime(options.crt, last == Stage::Executable ? LinkOutput::Executable : LinkOutput::None);
            if (phase) phase("parse and lower AST");
            const Frontend::CompilationTarget target{options.target, options.buildFlags, options.buildOptions};
            bool usesTarget = false;
            for (const auto* source : inputs) {
                if (checkpoint) checkpoint();
                auto& file = syntax.emplace_back(Syntax{*source, Frontend::lex(*source), {}, {}});
                if (last == Stage::Token) continue;
                file.parsed = Frontend::parse(*source, file.lexed);
                target.select(*source, file.lexed, file.parsed);
                usesTarget = usesTarget || Frontend::CompilationTarget::usesTarget(*source, file.lexed, file.parsed);
                if (last == Stage::CST) continue;
                if (last == Stage::AST || localAST) {
                    file.local = std::make_unique<LocalAST>();
                    file.local->ast = Frontend::lowerAST(*source, file.lexed, file.parsed, file.local->names);
                }
                if (last == Stage::AST) continue;
                auto& unit = program.emplace_back(Frontend::ProgramFile{
                    .ast = Frontend::lowerAST(*source, file.lexed, file.parsed, names), .path = source->path(),
                    .buildFlags = &options.buildFlags, .buildOptions = &options.buildOptions, .sourceBytes = source->bytes()
                });
                for (const auto& diagnostic : file.lexed.diagnostics)
                    if (diagnostic.severity == Frontend::DiagnosticSeverity::Error) unit.syntaxErrors.push_back(diagnostic.range);
                for (const auto& diagnostic : file.parsed.diagnostics)
                    if (diagnostic.severity == Frontend::DiagnosticSeverity::Error && diagnostic.code != "parse.hole") unit.syntaxErrors.push_back(diagnostic.range);
                for (const auto& item : file.parsed.guardedDiagnostics) {
                    if (item.diagnostic.severity != Frontend::DiagnosticSeverity::Error) continue;
                    if (item.branch) unit.guardedSyntaxErrors.push_back({item.diagnostic.range, *item.branch});
                    else unit.syntaxErrors.push_back(item.diagnostic.range);
                }
            }
            if (last > Stage::AST && !program.empty()) {
                if (!paths.headers.empty() || !paths.standardHeaders.empty()) {
                    if (phase) phase("C headers");
                    importHeaders(crt, editorHints || cursor, cursor ? cursor->cPrefix : std::nullopt);
                }
                if (usesTarget) program.push_back(target.module(sources.add("<#target>", target.declarations()), names));
                if (phase) phase("modules and names");
                graph = Frontend::resolveModules(program, names, &imports);
                reportTranslationConflicts();
                index.emplace(graph, program, imports);
                for (const auto& file : program) {
                    if (checkpoint) checkpoint();
                    const auto position = cursor && file.ast.file == cursor->file ? std::optional{cursor->offset} : std::nullopt;
                    resolved.emplace(file.ast.file, Frontend::resolveNames(file, *index, names, editorHints || cursor, checkUnused, position));
                }
                std::optional<Frontend::DocumentationResolver> docs;
                for (const auto& file : syntax) {
                    if (checkpoint) checkpoint();
                    if (file.lexed.documentation.empty()) continue;
                    if (!docs) docs.emplace(documentation, *index, resolved, names);
                    docs->collect(file.source, file.lexed);
                }
                if (ready) ready(Stage::Names);
                if (last >= Stage::Types) {
                    if (phase) phase("types");
                    auto* definitions = cursor || editorHints || checkUnused || last >= Stage::MIR ? &genericDefinitions.emplace() : nullptr;
                    if (definitions) definitions->ownershipOnly = !editorHints && !checkUnused;
                    Frontend::CursorBody body;
                    if (cursor) {
                        if (cursor->rewritten) body.placeholder = Frontend::SourceRange{cursor->file, cursor->offset, cursor->offset};
                        definitions->ownershipOnly = false;
                        if (const auto found = index->files.find(cursor->file); found != index->files.end()) {
                            const auto& ast = found->second->ast;
                            for (std::size_t i = 0; i < ast.exprs.size(); ++i) {
                                const auto* member = std::get_if<Frontend::MemberExpr>(&ast.exprs[i].syntax);
                                if (member && member->member.name && member->member.name->at.source.begin == cursor->offset)
                                    body.member = std::pair{ast.file, Frontend::ExprID{i}};
                                const auto* path = std::get_if<Frontend::PathExpr>(&ast.exprs[i].syntax);
                                if (path && path->segment.name && path->segment.name->at.source.begin == cursor->offset)
                                    body.path = Frontend::CursorBody::Path{path->base, path->segment.name->at.source};
                            }
                            for (const auto& node : ast.types)
                                if (const auto* path = std::get_if<Frontend::PathType>(&node.syntax); path && path->segment.name
                                    && path->segment.name->at.source.begin == cursor->offset)
                                    body.path = Frontend::CursorBody::Path{path->base, path->segment.name->at.source};
                            for (std::size_t i = 0; i < ast.decls.size(); ++i) {
                                const auto statement = std::visit([](const auto& decl) -> std::optional<Frontend::StmtID> {
                                    using D = std::decay_t<decltype(decl)>;
                                    if constexpr (std::is_same_v<D, Frontend::FunctionDecl> || std::is_same_v<D, Frontend::OperatorDecl>
                                        || std::is_same_v<D, Frontend::DestructorDecl>) return decl.body;
                                    else return {};
                                }, ast.decls[i].syntax);
                                if (statement) {
                                    const auto at = ast.stmts[statement->index].source;
                                    if (at.begin <= cursor->offset && cursor->offset < at.end) {
                                        body.declaration = Frontend::DeclarationRef{cursor->file, Frontend::DeclID{i}};
                                        body.extent = at;
                                    }
                                }
                            }
                        }
                    }
                    types = Frontend::checkTypes(*index, resolved, names, options.instantiationDepth, definitions, checkpoint,
                        editorHints && !cursor, cursor ? &body : nullptr, memoryLayouts);
                    for (auto& [file, result] : resolved) {
                        if (checkpoint) checkpoint();
                        std::erase_if(result.diagnostics, [&](const Frontend::Diagnostic& d) { return types.discarded(d.range); });
                        addModulePathHelp(result);
                    }
                    if (ready) ready(Stage::Types);
                    if (checkUnused && !types.stopped) {
                        if (phase) phase("unused names");
                        Frontend::UnusedNames(*index, resolved, types, definitions, documentation, names)
                            .check(editorHints, singleEditorFile, types.diagnostics, syntax, checkpoint);
                    }
                    if (last >= Stage::MIR && !types.stopped) {
                        if (phase) phase("MIR");
                        const Frontend::MIR::Options options{.checkWrappable = !this->options.unchecked, .recordImplicitCopies = editorHints,
                            .cleanupFiles = openFiles};
                        mir = Frontend::lowerMIR(*index, resolved, names, types, options, checkpoint);
                        if (editorHints && definitions && openFiles && !openFiles->empty()) {
                            // Both the symbolic hints and the cleanup hovers are requested per open file.
                            std::vector<std::size_t> openDefinitions;
                            for (const auto body : definitions->bodies)
                                if (openFiles->contains(definitions->types.instances[body].source.file)) openDefinitions.push_back(body);
                            if (!openDefinitions.empty())
                                definitionMIR = Frontend::MIR::lower(*index, resolved, names, definitions->types, options, openDefinitions, checkpoint);
                        }
                        if (definitions) for (auto& fn : definitionMIR.functions) {
                            if (checkpoint) checkpoint();
                            const auto& table = definitions->types.table;
                            if (!fn.cleanupSites.empty() && !Frontend::MIR::validate(fn, table))
                                Frontend::MIR::InitializationAnalysis(fn, definitionMIR, table, {}, checkpoint).run();
                        }
                        if (definitions && !definitions->ownershipBodies.empty()) {
                            auto proof = options;
                            proof.recordImplicitCopies = false;
                            proof.cleanupFiles = nullptr;
                            proof.checkDefinitionOwnership = true;
                            auto symbolic = Frontend::MIR::lower(*index, resolved, names, definitions->types, proof, definitions->ownershipBodies, checkpoint);
                            Frontend::GenericBodyChecks::publishIndependent(
                                Frontend::MIR::definitionOwnership(symbolic, *definitions, checkpoint), mir.diagnostics);
                            mir.redundantDups.merge(symbolic.redundantDups);
                        }
                        Frontend::MIR::publishRedundantDups(mir, *index, names, types);
                        if (!editorHints) genericDefinitions.reset();
                    }
                }
            }
            if (phase) phase("compiler diagnostics");
            auto check = [&](const Frontend::Diagnostic& item) { failed |= item.severity == Frontend::DiagnosticSeverity::Error; };
            forEachDiagnostic(check, [&](const HeaderDiagnostic&, const std::string_view, Frontend::DiagnosticSeverity severity) {
                failed |= severity == Frontend::DiagnosticSeverity::Error;
            });
            if (!failed && last >= Stage::IR && cNative.units.empty() && !mir.cClosures.empty()) {
                auto parsed = loadHeaders({}, {}, {}, crt);
                if (!parsed->unit) failed = true;
                else {
                    cNative.units.emplace(0, parsed->unit.get());
                    headers.push_back(std::move(parsed));
                }
            }
        }

        inline bool hasModulePathAlternative(const Frontend::ProgramTypes& checked,
            const Frontend::ModulePathAlternative& alternate, Frontend::SourceRange use) const {
            if (!index) return false;
            const auto hasMember = [&](const Frontend::TypedBinding& binding) {
                if (binding.site != alternate.variable) return false;
                const auto owner = checked.table.withoutOuterAttributes(binding.type);
                const auto& type = checked.table[owner];
                if (type.form != Frontend::TypeForm::Nominal || !type.declaration) return false;
                const auto members = index->members.find(*type.declaration);
                if (members == index->members.end()) return false;
                const auto member = members->second.names.find(alternate.member);
                if (member == members->second.names.end() || !member->second.identity) return false;
                if (member->second.kind == "variant") return true;
                if (member->second.kind != "method" || !members->second.fieldVisible(alternate.member, use, names)) return false;
                const auto& ref = std::get<Frontend::DeclarationRef>(*member->second.identity);
                const auto& syntax = index->files.at(ref.file)->ast.decls[ref.declaration.index].syntax;
                const auto& method = std::get<Frontend::FunctionDecl>(syntax);
                return method.parameters.items.empty() || !method.parameters.items.front().receiver;
            };
            const auto file = checked.files.find(alternate.variable.file);
            if (file != checked.files.end() && std::ranges::any_of(file->second.declarations, hasMember)) return true;
            return std::ranges::any_of(checked.instances, [&](const auto& instance) {
                return instance.contains(alternate.variable) && std::ranges::any_of(instance.declarations, hasMember);
            });
        }

        inline void addModulePathHelp(Frontend::FileNames& resolved) const {
            if (resolved.modulePathAlternatives.empty()) return;
            for (auto& diagnostic : resolved.diagnostics) {
                if (diagnostic.code != "resolve.path-item" || !diagnostic.help.empty()) continue;
                const auto found = resolved.modulePathAlternatives.find(diagnostic.range);
                if (found == resolved.modulePathAlternatives.end()) continue;
                const auto& path = found->second;
                if (!hasModulePathAlternative(types, path, diagnostic.range)
                    && (!genericDefinitions || !hasModulePathAlternative(genericDefinitions->types, path, diagnostic.range))) continue;
                diagnostic.help = "Write " + Frontend::diagnosticCode("type(" + std::string(names.text(path.root))
                    + "):" + std::string(names.text(path.member))) + " to use the member of the variable's type.";
            }
        }

        template <typename Report, typename ReportHeaders>
        inline void forEachDiagnostic(Report output, ReportHeaders reportHeaders) const {
            const auto report = [&](const Frontend::Diagnostic& diagnostic) {
                using Severity = Frontend::DiagnosticSeverity;
                if (diagnostic.severity != Severity::Warning) return output(diagnostic);
                assert(Frontend::findWarning(diagnostic.code) && "Unregistered warning code");
                if (!options.warnings.enabled(diagnostic.code)) return;
                if (!promoteWarnings) return output(diagnostic);
                auto promoted = diagnostic;
                promoted.severity = Severity::Error;
                output(promoted);
            };
            for (const auto& file : syntax) {
                for (const auto& d : file.lexed.diagnostics) report(d);
                for (const auto& d : file.parsed.diagnostics) report(d);
                for (const auto& item : file.parsed.guardedDiagnostics)
                    if (!item.branch || (types.selected(*item.branch) && !types.discarded(item.diagnostic.range))) report(item.diagnostic);
            }
            bool omitNote = false;
            for (std::size_t i = 0; i != headerDiagnostics.items.size(); ++i) {
                using Level = clang::DiagnosticsEngine;
                using Severity = Frontend::DiagnosticSeverity;
                const auto& header = headerDiagnostics.items[i];
                if (header.level != Level::Note)
                    omitNote = header.level == Level::Warning && !options.warnings.enabledByDefault;
                if (omitNote) continue;
                const auto end = i + 1 == headerDiagnostics.items.size() ? headerDiagnostics.text.size() : headerDiagnostics.items[i + 1].textBegin;
                const auto formatted = std::string_view(headerDiagnostics.text).substr(header.textBegin, end - header.textBegin);
                const auto error = header.level >= Level::Error || (header.level == Level::Warning && promoteWarnings);
                reportHeaders(header, formatted, error ? Severity::Error : Severity::Warning);
            }
            for (const auto& d : graph.diagnostics) report(d);
            for (const auto& file : program) {
                if (auto it = resolved.find(file.ast.file); it != resolved.end())
                    for (const auto& d : it->second.diagnostics) report(d);
            }
            for (const auto& d : documentation.diagnostics) report(d);
            for (const auto& d : types.diagnostics) report(d);
            for (const auto& d : mir.diagnostics) report(d);
        }

        inline std::string relatedMessage(const Frontend::DiagnosticRelated& note) const {
            const auto* at = std::get_if<Frontend::SourceRange>(&note.location);
            if (!at || !note.includeSource) return note.message;
            const auto text = sources.file(at->file).bytes().substr(at->begin, at->end - at->begin);
            return note.message + " " + Frontend::diagnosticCode(text);
        }

    private:
        const AnalysisOptions& options;
        const std::filesystem::path& executable;
        const SourceOverrides& edits;
        HeaderCache* headerCache;
        std::set<Frontend::FileID> standardFiles;

        inline bool excluded(const Frontend::SourceFile& source) const {
            const auto tokens = Frontend::lex(source);
            const auto tree = Frontend::parse(source, tokens);
            Frontend::Interner symbols;
            const auto ast = Frontend::lowerAST(source, tokens, tree, symbols);
            std::string module;
            if (ast.module)
                for (const auto& segment : ast.module->segments) {
                    if (!module.empty()) module += ":";
                    module += symbols.text(segment.symbol);
                }
            return std::ranges::find(options.excludedModules, module) != options.excludedModules.end();
        }

        inline std::shared_ptr<HeaderParse> loadHeaders(const std::vector<std::filesystem::path>& files,
            const std::vector<std::string>& includePaths, const std::vector<std::string>& definitions, CRuntime crt) {
            auto parsed = parseHeaders(files, includePaths, definitions, "x86_64-pc-windows-msvc", crt, executable, edits, headerCache);
            for (auto item : parsed->diagnostics.items) {
                item.textBegin += headerDiagnostics.text.size();
                headerDiagnostics.items.push_back(std::move(item));
            }
            headerDiagnostics.text += parsed->diagnostics.text;
            if (parsed->dependencies) headerDependencies.push_back(parsed->dependencies);
            return parsed;
        }

        inline void importHeaders(CRuntime crt, bool editor, std::optional<std::string_view> cPrefix) {
            const auto preliminary = Frontend::resolveModules(program, names, nullptr);
            std::set<std::size_t> standardModules;
            for (auto file : standardFiles) standardModules.insert(preliminary.files.at(file).module.index);
            std::set<std::string> commonNames, standardNames;
            for (const auto& [file, scope] : preliminary.files) {
                const bool ownHeaders = !paths.standardHeaders.empty() && standardModules.contains(scope.module.index);
                if (ownHeaders) imports.standardScope.insert(file);
                for (const auto& [site, use] : scope.uses)
                    if (use.target && std::holds_alternative<Frontend::CDeclaration>(*use.target))
                        (ownHeaders ? standardNames : commonNames).insert(std::string(names.text(use.name.symbol)));
            }
            auto lock = headerCache ? headerCache->lock() : std::unique_lock<std::mutex>{};
            auto load = [&](const auto& files, auto requested, Frontend::CNamespace& table) {
                if (files.empty()) return;
                auto parsed = loadHeaders(files, options.includePaths, options.definitions, crt);
                if (!parsed->unit) {
                    failed = true;
                    return;
                }
                auto& unit = *parsed->unit;
                HeaderTranslator translator(unit.getASTContext());
                if (cPrefix) translator.completeNames(*cPrefix, requested);
                translator.append(requested, table, imports, cNative, unit, sources, names, program);
                headers.push_back(std::move(parsed));
            };
            load(paths.headers, commonNames, imports.common);
            if (!imports.standardScope.empty()) {
                auto files = paths.headers;
                files.insert(files.end(), paths.standardHeaders.begin(), paths.standardHeaders.end());
                load(files, standardNames, imports.standard);
            }
            if (!editor) return;
            // The rest of the LSP reads these strings without touching the cached Clang AST.
            for (const auto& [site, declaration] : cNative.declarations) {
                auto& display = cDisplay[site];
                auto policy = declaration->getASTContext().getPrintingPolicy();
                policy.TerseOutput = true;
                policy.SuppressInitializers = true;
                const auto* fn = llvm::dyn_cast<clang::FunctionDecl>(declaration);
                policy.SuppressDeclAttributes = fn != nullptr;
                llvm::raw_string_ostream output(display.prototype);
                declaration->print(output, policy);
                display.documentation = headerDocumentation(*declaration);
                if (!fn) continue;
                display.variadic = fn->isVariadic();
                auto& parameters = display.parameters.emplace();
                for (const auto* parameter : fn->parameters()) parameters.push_back(parameter->getNameAsString());
            }
        }

        static inline std::string headerDocumentation(const clang::Decl& declaration) {
            auto& context = declaration.getASTContext();
            const auto& sources = context.getSourceManager();
            const clang::Decl* owner = nullptr;
            const auto* attached = context.getRawCommentForAnyRedecl(&declaration, &owner);
            const auto format = [&](const clang::RawComment& comment) {
                return comment.getFormattedText(sources, context.getDiagnostics());
            };
            if (attached && attached->isDocumentation()) {
                if (!attached->isMerged()) return format(*attached);
                // With ParseAllComments, a merged range may contain ordinary
                // lines. Keep the explicitly marked documentation together.
                const auto raw = attached->getRawText(sources);
                std::optional<clang::SourceRange> formal;
                bool contiguous = false;
                for (auto text = raw.ltrim(); !text.empty();) {
                    const auto offset = static_cast<int>(text.data() - raw.data());
                    const bool line = text.starts_with("//");
                    const auto end = line ? text.find_first_of("\r\n") : text.find("*/");
                    const auto length = end == text.npos ? text.size() : end + (line ? 0 : 2);
                    if (!length) break;
                    const auto start = attached->getBeginLoc().getLocWithOffset(offset);
                    const auto finish = start.getLocWithOffset(static_cast<int>(length));
                    const clang::RawComment piece(sources, {start, finish}, context.getLangOpts().CommentOpts, false);
                    if (piece.isDocumentation()) {
                        if (contiguous) formal->setEnd(finish);
                        else formal = clang::SourceRange(start, finish);
                        contiguous = true;
                    } else {
                        if (formal && attached->isTrailingComment()) break;
                        contiguous = false;
                    }
                    text = text.drop_front(length).ltrim();
                }
                if (formal) return format(clang::RawComment(sources, *formal, context.getLangOpts().CommentOpts, true));
            }

            // Clang does not attach ordinary trailing comments to function declarations.
            const auto end = clang::Lexer::getLocForEndOfToken(sources.getExpansionLoc(declaration.getEndLoc()), 0, sources,
                context.getLangOpts());
            if (end.isValid()) {
                const auto [file, offset] = sources.getDecomposedLoc(end);
                if (const auto* comments = context.Comments.getCommentsInFile(file)) {
                    const auto after = comments->lower_bound(offset);
                    if (after != comments->end() && (after->second->isOrdinary() || after->second->isMerged()) &&
                        sources.getLineNumber(file, offset) == sources.getLineNumber(file, after->first)) {
                        const auto gap = sources.getBufferData(file).substr(offset, after->first - offset).trim();
                        if (gap.empty() || gap == ";" || gap == ",") attached = after->second;
                    }
                }
            }
            if (!attached) return {};
            const auto begin = sources.getExpansionLoc((owner ? *owner : declaration).getBeginLoc());
            const auto commentEnd = attached->getEndLoc();
            const auto commentBegin = attached->getBeginLoc();
            const bool leading = begin.isValid() && commentEnd.isValid() && sources.getFileID(begin) == sources.getFileID(commentEnd)
                && sources.getSpellingLineNumber(commentEnd) + 1 == sources.getSpellingLineNumber(begin);
            const bool trailing = end.isValid() && commentBegin.isValid() && sources.getFileID(end) == sources.getFileID(commentBegin)
                && sources.getSpellingLineNumber(end) == sources.getSpellingLineNumber(commentBegin)
                && sources.isBeforeInTranslationUnit(end, commentBegin);
            if (!leading && !trailing) return {};
            const auto formatted = format(*attached);
            std::string result;
            for (llvm::StringRef rest(formatted); !rest.empty();) {
                const auto [line, next] = rest.split('\n');
                if (line.empty() || line.find_first_not_of("-=*/ \t\r") != llvm::StringRef::npos) {
                    if (!result.empty()) result += '\n';
                    result += line;
                }
                rest = next;
            }
            return llvm::StringRef(result).trim().str();
        }

        inline void reportTranslationConflicts() {
            for (const auto& conflict : imports.conflicts) {
                std::optional<Frontend::SourceRange> other, exact;
                for (const auto& [file, scope] : graph.files) {
                    for (const auto& [offset, use] : scope.uses) {
                        const auto* ref = use.target ? std::get_if<Frontend::DeclarationRef>(&*use.target) : nullptr;
                        if (!ref || ref->file != conflict.declaration.file) continue;
                        if (!other) other = use.name.at.source;
                        if (*ref == conflict.declaration && !exact) exact = use.name.at.source;
                    }
                }
                const auto fallback = Frontend::SourceRange{inputs.front()->id(), 0, 0};
                graph.diagnostics.push_back({"resolve.c-translation-conflict",
                    "The C declaration " + Frontend::diagnosticCode(conflict.name) + " has incompatible translations.",
                    exact.value_or(other.value_or(fallback)), {{conflict.first, "First C translation"}, {conflict.second, "Second C translation"}}});
            }
        }
    };
} // namespace AOO::Boot