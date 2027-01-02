#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <clang/AST/Attr.h>
#include <clang/AST/RecordLayout.h>
#include <clang/Basic/Version.h>
#include <clang/Frontend/ASTUnit.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/TextDiagnosticPrinter.h>
#include <clang/Lex/PreprocessorOptions.h>
#include <clang/Lex/Preprocessor.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/Support/MathExtras.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Process.h>
#include <llvm/Support/VirtualFileSystem.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/WindowsDriver/MSVCPaths.h>

#include "HeaderTrace.hpp"
#include "SourceInputs.hpp"
#include "backend/CNativeDeclarations.hpp"
#include "frontend.hpp"

namespace AOO::Boot {
    struct HeaderDiagnostic {
        clang::DiagnosticsEngine::Level level;
        unsigned id;
        std::string message;
        std::optional<Frontend::CLocation> location;
        std::size_t textBegin;
    };

    struct HeaderDiagnostics {
        std::vector<HeaderDiagnostic> items;
        std::string text;
        llvm::raw_string_ostream stream{text};
    };

    // Keep Clang's exact CLI formatting (including source lines and carets)
    // alongside the structured data while the source manager is still alive.
    struct HeaderDiagnosticPrinter final : clang::TextDiagnosticPrinter {
        HeaderDiagnostics& output;

        inline HeaderDiagnosticPrinter(HeaderDiagnostics& output, clang::DiagnosticOptions& options) :
            clang::TextDiagnosticPrinter(output.stream, options),
            output(output) {}

        inline void HandleDiagnostic(clang::DiagnosticsEngine::Level level, const clang::Diagnostic& info) override {
            const auto textBegin = output.text.size();
            clang::TextDiagnosticPrinter::HandleDiagnostic(level, info);
            llvm::SmallString<128> message;
            info.FormatDiagnostic(message);
            std::optional<Frontend::CLocation> location;
            if (info.hasSourceManager() && info.getLocation().isValid()) {
                const auto& manager = info.getSourceManager();
                const auto where = manager.getPresumedLoc(manager.getExpansionLoc(info.getLocation()));
                if (where.isValid()) location = Frontend::CLocation{where.getFilename(), where.getLine(), where.getColumn()};
            }
            output.items.push_back({level, info.getID(), message.str().str(), std::move(location), textBegin});
        }
    };

    struct HeaderFileSystem final : llvm::vfs::InMemoryFileSystem {
        inline void addHeader(const std::filesystem::path& file, const std::string& text) {
            auto path = std::filesystem::absolute(file).lexically_normal();
            const auto name = SourceInputs::utf8(path);
            addFile(name, 0, llvm::MemoryBuffer::getMemBufferCopy(text, name));
            aliases.add(PathIdentity(path), path);
            hasHeaders = true;
#ifdef _WIN32
            while (spellings.insert(path).second && path.has_relative_path()) path = path.parent_path();
#endif
        }

        // LLVM's memory filesystem is case-sensitive even on Windows. Resolve
        // Clang's lookups to the spelling used when the document was opened.
        inline llvm::ErrorOr<llvm::vfs::Status> status(const llvm::Twine& path) override {
            return InMemoryFileSystem::status(spelling(path));
        }

        inline llvm::ErrorOr<std::unique_ptr<llvm::vfs::File>> openFileForRead(const llvm::Twine& path) override {
            return InMemoryFileSystem::openFileForRead(spelling(path));
        }

        inline llvm::vfs::directory_iterator dir_begin(const llvm::Twine& path, std::error_code& error) override {
            return InMemoryFileSystem::dir_begin(spelling(path), error);
        }

    private:
        Boot::PathIndex<std::filesystem::path> aliases;
        bool hasHeaders = false;
#ifdef _WIN32
        std::set<std::filesystem::path, PathLess> spellings;
#endif

        inline std::string spelling(const llvm::Twine& path) {
#ifdef _WIN32
            llvm::SmallString<128> full;
            if (spellings.empty() || getRealPath(path, full)) return path.str();
            auto it = spellings.find(SourceInputs::filesystemPath(full.str()).make_preferred());
            if (it != spellings.end()) return SourceInputs::utf8(*it);
#endif
            if (hasHeaders) {
                const auto native = SourceInputs::filesystemPath(path.str());
                const auto ext = native.extension();
                const PathLess less;
                if (!less(ext, ".h") && !less(".h", ext))
                    if (const auto* alias = aliases.find(PathIdentity(native))) return SourceInputs::utf8(*alias);
            }
            return path.str();
        }
    };

    inline bool findVCToolChain(llvm::vfs::FileSystem& fs, std::string& path, llvm::ToolsetLayout& layout) {
#ifdef _WIN32
        // Ask LLVM whether any PATH entry even has a toolchain layout before
        // touching disk. A possible match still needs the real filesystem.
        struct ToolchainPathProbe final : llvm::vfs::ProxyFileSystem {
            using ProxyFileSystem::ProxyFileSystem;
            inline bool exists(const llvm::Twine&) override { return true; }
        } shape(llvm::vfs::getRealFileSystem());
        if (!llvm::findVCToolChainViaEnvironment(shape, path, layout)) return false;
#endif
        return llvm::findVCToolChainViaEnvironment(fs, path, layout);
    }

    inline std::vector<std::string> headerArguments(
        const std::vector<std::filesystem::path>& headers,
        const std::vector<std::string>& includes,
        const std::vector<std::string>& definitions,
        const std::string& target,
        CRuntime crt,
        const std::filesystem::path& executable,
        llvm::vfs::FileSystem& fs,
        const std::string& main
    ) {
        std::vector<std::string> args{
            "-x",
            "c",
            "-std=c17",
            "-triple",
            target,
            "-fsyntax-only",
            "-fparse-all-comments",
            "-fno-builtin",
            "-Wno-deprecated-non-prototype",
            "-fms-extensions",
            "-fms-compatibility-version=19.40",
            "-D_MT"
        };
        if (crt == CRuntime::Dynamic) args.emplace_back("-D_DLL");
        for (const auto& path : includes) args.push_back("-I" + path);
        for (const auto& macro : definitions) args.push_back("-D" + macro);
        // In a source checkout the Clang resource headers have not been installed.
        auto systemInclude = [&](const std::filesystem::path& path) {
            args.push_back("-isystem");
            args.push_back(SourceInputs::utf8(path));
        };
        auto resources = executable.parent_path().parent_path() / "lib/clang" / std::to_string(CLANG_VERSION_MAJOR) / "include";
        if (!std::filesystem::is_directory(resources))
            resources = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path() / "libs/llvm/clang/lib/Headers";
        systemInclude(resources);
        if (const auto paths = llvm::sys::Process::GetEnv("INCLUDE"); paths && !paths->empty()) {
            llvm::SmallVector<llvm::StringRef> directories;
            llvm::StringRef(*paths).split(directories, ';', -1, false);
            for (auto directory : directories) systemInclude(SourceInputs::filesystemPath(directory.str()));
        }
        else {
            std::string vc, sdk, includesVersion, libsVersion;
            llvm::ToolsetLayout layout;
            if (findVCToolChain(fs, vc, layout) || llvm::findVCToolChainViaSetupConfig(fs, {}, vc, layout))
                systemInclude(SourceInputs::filesystemPath(vc) / "include");
            int major = 0;
            if (llvm::getWindowsSDKDir(fs, {}, {}, {}, sdk, major, includesVersion, libsVersion))
                for (auto dir : {"ucrt", "shared", "um", "winrt"})
                    systemInclude(SourceInputs::filesystemPath(sdk) / "Include" / includesVersion / dir);
        }
        for (const auto& header : headers) {
            args.push_back("-include");
            args.push_back(SourceInputs::utf8(std::filesystem::absolute(header)));
        }
        args.push_back(main);
        return args;
    }

    // The printer and its stream must outlive diagnostics held by the AST.
    // The VFS may reference trace while destroying the compiler's file manager.
    struct HeaderParse {
        HeaderDiagnostics diagnostics;
        HeaderTrace trace;
        std::shared_ptr<const HeaderDependencies> dependencies;
        std::shared_ptr<clang::DiagnosticOptions> options = std::make_shared<clang::DiagnosticOptions>();
        std::unique_ptr<clang::ASTUnit> unit;

        inline std::size_t estimate() const {
            const auto& ctx = unit->getASTContext();
            const auto& sm = unit->getSourceManager();
            const auto buffers = sm.getMemoryBufferSizes();
            // Allow for FileManager, preprocessor tables and retained indexes
            // not all exposed by the Clang memory accounting APIs.
            return 512 * 1024 + trace.estimate() + diagnostics.text.size() * 2
                + ctx.getASTAllocatedMemory() + ctx.getSideTableAllocatedMemory()
                + sm.getContentCacheSize() + sm.getDataStructureSizes()
                + std::max(trace.readBytes(), buffers.malloc_bytes + buffers.mmap_bytes)
                + unit->getPreprocessor().getIdentifierTable().getAllocator().getTotalMemory();
        }
    };

    using HeaderOverlay = std::vector<std::pair<std::filesystem::path, SourceOverrides::Text>>;

    inline auto headerFileSystem(const std::string& main, const HeaderOverlay& edits) {
        auto memory = llvm::makeIntrusiveRefCnt<HeaderFileSystem>();
        memory->addFile(main, 0, llvm::MemoryBuffer::getMemBuffer(""));
        for (const auto& [path, text] : edits) memory->addHeader(path, *text);
        auto fs = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(llvm::vfs::getRealFileSystem());
        fs->pushOverlay(memory);
        return fs;
    }

    inline std::shared_ptr<HeaderParse> parseHeaders(const std::vector<std::string>& args,
        llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> fs, bool capture) {
        auto result = std::make_shared<HeaderParse>();
        auto diagnostics = clang::CompilerInstance::createDiagnostics(*fs, *result->options,
            new HeaderDiagnosticPrinter(result->diagnostics, *result->options));
        std::vector<const char*> argv;
        for (const auto& arg : args) argv.push_back(arg.c_str());
        auto invocation = std::make_shared<clang::CompilerInvocation>();
        if (!clang::CompilerInvocation::CreateFromArgs(*invocation, argv, *diagnostics)) return result;
        auto search = capture ? llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem>(
            new HeaderTrace::FileSystemView(fs, result->trace)) : fs;
        auto files = llvm::makeIntrusiveRefCnt<clang::FileManager>(invocation->getFileSystemOpts(), search);
        result->unit = clang::ASTUnit::LoadFromCompilerInvocation(
            std::move(invocation), std::make_shared<clang::PCHContainerOperations>(),
            result->options, diagnostics, files);
        if (diagnostics->hasErrorOccurred()) result->unit.reset();
        if (capture) {
            auto dependencies = result->trace.dependencies();
            if (result->unit) {
                const auto& manager = result->unit->getSourceManager();
                for (auto it = manager.fileinfo_begin(); it != manager.fileinfo_end(); ++it) {
                    auto path = SourceInputs::filesystemPath(it->first.getName().str());
                    if (path.extension() == ".h") dependencies->include(PathIdentity(path));
                }
            }
            result->dependencies = std::move(dependencies);
        }
        return result;
    }

    class HeaderCache {
        using Clock = std::chrono::steady_clock;
        static constexpr std::size_t maxEntries = 8;
        static constexpr std::size_t maxBytes = 128 * 1024 * 1024;

        struct Configuration {
            std::vector<std::string> args;
            std::string cwd;
            std::optional<std::string> timeZone;
            HeaderOverlay edits;
            inline bool operator==(const Configuration& other) const {
                return args == other.args && cwd == other.cwd && timeZone == other.timeZone &&
                    std::ranges::equal(edits, other.edits, [](const auto& a, const auto& b) {
                        return a.first == b.first && (a.second == b.second || *a.second == *b.second);
                    });
            }
        };

        struct Entry {
            Configuration configuration;
            std::shared_ptr<HeaderParse> result;
            std::size_t bytes;
        };

    public:
        struct Metric {
            const char* result;
            std::size_t entries, bytes, evictions;
            Clock::duration discovery, validation, parse;
        };
        using Report = std::function<void(const Metric&)>;

        inline explicit HeaderCache(Report report) : report(std::move(report)) {}
        inline std::unique_lock<std::mutex> lock() { return std::unique_lock(mutex); }

        inline std::shared_ptr<HeaderParse> load(Configuration configuration,
            llvm::IntrusiveRefCntPtr<llvm::vfs::FileSystem> fs, Clock::duration discovery) {
            const auto validationStart = Clock::now();
            const auto entry = std::ranges::find(entries, configuration, &Entry::configuration);
            const bool found = entry != entries.end();
            if (found && entry->result->trace.verify(*fs, virtualDevice)) {
                auto result = entry->result;
                entries.splice(entries.begin(), entries, entry);
                report({"hit", entries.size(), bytes, 0, discovery, Clock::now() - validationStart, {}});
                return result;
            }
            if (found) {
                bytes -= entry->bytes;
                entries.erase(entry);
            }
            auto validation = Clock::now() - validationStart;
            const auto parseStart = Clock::now();
            auto result = parseHeaders(configuration.args, fs, true);
            const auto parse = Clock::now() - parseStart;
            const auto evictStart = Clock::now();
            const auto cacheable = result->unit && !result->unit->getPreprocessor().SawDateOrTime()
                && !result->unit->getASTContext().getExternalSource() && result->trace.verify(*fs, virtualDevice);
            validation += Clock::now() - evictStart;
            std::size_t evictions = 0;
            if (cacheable) {
                auto weight = result->estimate();
                for (const auto& [path, text] : configuration.edits) weight += path.native().size() * 4 + text->size() * 2 + 256;
                for (const auto& arg : configuration.args) weight += arg.size() + sizeof(std::string);
                if (weight <= maxBytes) {
                    while (entries.size() >= maxEntries || bytes > maxBytes - weight) {
                        bytes -= entries.back().bytes;
                        entries.pop_back();
                        ++evictions;
                    }
                    entries.push_front({std::move(configuration), result, weight});
                    bytes += weight;
                    report({found ? "invalidated" : "miss", entries.size(), bytes, evictions, discovery, validation, parse});
                    return result;
                }
            }
            report({"bypass", entries.size(), bytes, evictions, discovery, validation, parse});
            return result;
        }

    private:
        std::mutex mutex;
        Report report;
        const std::uint64_t virtualDevice = llvm::vfs::getNextVirtualUniqueID().getDevice();
        std::list<Entry> entries;
        std::size_t bytes = 0;

        friend inline std::shared_ptr<HeaderParse> parseHeaders(
            const std::vector<std::filesystem::path>&, const std::vector<std::string>&, const std::vector<std::string>&,
            const std::string&, CRuntime, const std::filesystem::path&, const SourceOverrides&, HeaderCache*);
    };

    inline std::shared_ptr<HeaderParse> parseHeaders(
        const std::vector<std::filesystem::path>& headers,
        const std::vector<std::string>& includes,
        const std::vector<std::string>& definitions,
        const std::string& target,
        CRuntime crt,
        const std::filesystem::path& executable,
        const SourceOverrides& edits = {},
        HeaderCache* cache = nullptr
    ) {
        const auto start = std::chrono::steady_clock::now();
        const auto cwd = std::filesystem::current_path();
        const auto main = SourceInputs::utf8(cwd / "<aoo-c-imports>.c");
        HeaderOverlay overlay;
        for (const auto& [file, text] : edits)
            if (file.extension() == ".h") overlay.emplace_back(file, text);
        auto fs = headerFileSystem(main, overlay);
        auto args = headerArguments(headers, includes, definitions, target, crt, executable, *fs, main);
        if (!cache) return parseHeaders(args, fs, false);
        return cache->load({std::move(args), SourceInputs::utf8(cwd), llvm::sys::Process::GetEnv("TZ"),
            std::move(overlay)}, fs, std::chrono::steady_clock::now() - start);
    }

    // Lower just the requested declarations and their record dependencies. The private
    // module lets ordinary AOO alias, field, variant and ownership checking serve C types too.
    struct HeaderTranslator {
    private:
        clang::ASTContext& context;
        std::map<std::string, const clang::NamedDecl*> items;
        std::map<const clang::TagDecl*, std::string> tagNames;
        std::map<const clang::RecordDecl*, std::string> records;
        std::set<std::string> reserved, incomplete, unsupportedRecords;
        std::map<std::string, Frontend::CKeywordType> keywords;
        std::map<std::string, Frontend::CExternal> externals;
        std::map<std::string, std::vector<std::string>> descriptions;
        std::map<std::string, const clang::NamedDecl*> generated;
        std::map<std::pair<std::string, std::string>, const clang::FieldDecl*> fieldOrigins;
        std::string source = "module c_headers;\n";
        std::map<std::size_t, const clang::NamedDecl*> sourceOrigins;

        inline Frontend::CLocation location(const clang::NamedDecl* decl) const {
            const auto& sm = context.getSourceManager();
            auto where = sm.getPresumedLoc(sm.getExpansionLoc(decl->getLocation()));
            return {where.getFilename(), where.getLine(), where.getColumn()};
        }

        inline Frontend::CImports::Identity recordIdentity(const clang::RecordDecl* declaration) const {
            if (const auto* definition = declaration->getDefinition()) {
                const auto& sm = context.getSourceManager();
                const auto at = sm.getFileLoc(definition->getLocation());
                return {"record", sm.getFilename(at).str(), sm.getSpellingLineNumber(at), sm.getSpellingColumnNumber(at)};
            }
            return {std::string(declaration->getKindName()), declaration->getNameAsString(), 0, 0};
        }

        inline std::string stableType(std::string_view spelling) const {
            const auto word = [](unsigned char c) { return c >= 0x80 || c == '_' || (c >= '0' && c <= '9')
                || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
            std::string key;
            for (std::size_t at = 0; at < spelling.size();) {
                if (!word(spelling[at])) { key += spelling[at++]; continue; }
                const auto first = at++;
                while (at < spelling.size() && word(spelling[at])) ++at;
                const auto name = spelling.substr(first, at - first);
                const auto known = generated.find(std::string(name));
                const auto* tag = known == generated.end() ? nullptr : llvm::dyn_cast<clang::RecordDecl>(known->second);
                if (!tag) key += name;
                else {
                    const auto [kind, identity, line, column] = recordIdentity(tag);
                    key += "@" + kind + ":" + std::to_string(identity.size()) + ":" + identity
                        + ":" + std::to_string(line) + ":" + std::to_string(column);
                }
            }
            return key;
        }

        inline void emit(const clang::NamedDecl* decl, std::string text) {
            sourceOrigins.emplace(source.size(), decl);
            source += text;
        }

        static inline bool reservedName(std::string_view name) {
            return std::ranges::find(Frontend::detail::keywords, name) != std::end(Frontend::detail::keywords) || Frontend::detail::isPrimitiveTypeName(name) || name == "true" || name == "false";
        }

        static inline std::string unique(std::string name, std::set<std::string>& taken) {
            if (reservedName(name)) name += '_';
            while (!taken.insert(name).second) name += '_';
            return name;
        }

        inline std::string record(const clang::RecordDecl* tag) {
            tag = llvm::cast<clang::RecordDecl>(tag->getCanonicalDecl());
            if (auto it = records.find(tag); it != records.end())
                return unsupportedRecords.contains(it->second) ? std::string{} : it->second;
            const auto spelling = tagNames.find(tag);
            auto name = spelling == tagNames.end()
                ? unique("anonymous_record" + std::to_string(records.size()), reserved) : spelling->second;
            records.emplace(tag, name);
            auto* definition = tag->getDefinition();
            generated[name] = definition ? definition : tag;
            bool complete = definition && !definition->hasFlexibleArrayMember() && !definition->hasAttr<clang::PackedAttr>();
            std::string body;
            std::vector<std::string> description{tag->isUnion() ? "union" : "struct"};
            std::set<std::string> names;
            if (definition)
                for (auto* field : definition->fields())
                    if (!field->isBitField() && field->getIdentifier() && !reservedName(field->getNameAsString())) names.insert(field->getNameAsString());
            unsigned anonymous = 0, runs = 0;
            std::uint64_t size = 0, align = 1, runEnd = 0;
            if (complete) {
                const auto& layout = context.getASTRecordLayout(definition);
                for (auto* field : definition->fields()) {
                    const auto offset = layout.getFieldOffset(field->getFieldIndex());
                    const auto qt = field->getType();
                    std::string spelling, member;
                    auto bytes = context.getTypeSizeInChars(qt).getQuantity();
                    auto alignment = context.getTypeAlignInChars(qt).getQuantity();
                    if (field->isBitField()) {
                        if (!field->getBitWidthValue()) {
                            runEnd = 0;
                            continue;
                        }
                        if (offset < runEnd && !tag->isUnion()) continue;
                        if (bytes != 1 && bytes != 2 && bytes != 4 && bytes != 8) {
                            complete = false;
                            break;
                        }
                        runEnd = offset + bytes * 8;
                        spelling = "u" + std::to_string(bytes * 8);
                        member = unique("bits" + std::to_string(runs++), names);
                    }
                    else {
                        runEnd = 0;
                        spelling = type(qt);
                        member = field->getNameAsString();
                        if (member.empty()) member = unique("anonymous" + std::to_string(anonymous++), names);
                        else if (reservedName(member)) member = unique(member, names);
                    }
                    if (spelling.empty()) {
                        unsupportedRecords.insert(name);
                        return {};
                    }
                    if (incomplete.contains(spelling) || field->getMaxAlignment()) {
                        complete = false;
                        break;
                    }
                    const auto position = tag->isUnion() ? 0 : llvm::alignTo(size, alignment);
                    if (position * 8 != offset) {
                        complete = false;
                        break;
                    }
                    size = std::max<std::uint64_t>(size, position + bytes);
                    align = std::max<std::uint64_t>(align, alignment);
                    fieldOrigins[{name, member}] = field;
                    description.push_back(member);
                    description.push_back(stableType(spelling));
                    description.push_back(std::to_string(offset));
                    body += tag->isUnion() ? member + "(" + spelling + "), " : "public " + spelling + " " + member + "; ";
                }
                complete &= llvm::alignTo(size, align) == layout.getSize().getQuantity() && align == layout.getAlignment().getQuantity();
            }
            if (!complete) {
                incomplete.insert(name);
                externals[name].incomplete = true;
                emit(generated.at(name), "type " + name + " {}\n");
                descriptions.emplace(name, std::vector<std::string>{"incomplete"});
            }
            else {
                description.push_back(std::to_string(size));
                description.push_back(std::to_string(align));
                descriptions.emplace(name, std::move(description));
                if (tag->isUnion()) emit(generated.at(name), "enum " + name + " as void { " + body + "}\n");
                else emit(generated.at(name), "type " + name + " { " + body + "dup = auto; }\n");
            }
            return name;
        }

        inline std::string type(clang::QualType qt) {
            if (qt.isNull()) return {};
            if (const auto* td = qt->getAs<clang::TypedefType>()) {
                auto name = td->getDecl()->getName();
                if (name == "size_t" || name == "uintptr_t") return "usize";
                if (name == "ssize_t" || name == "intptr_t" || name == "ptrdiff_t") return "isize";
                return type(td->getDecl()->getUnderlyingType());
            }
            if (const auto* p = qt->getAs<clang::PointerType>()) {
                const auto pointee = p->getPointeeType();
                if (const auto* fn = pointee->getAs<clang::FunctionType>()) {
                    auto result = type(fn->getReturnType());
                    const auto* prototype = llvm::dyn_cast<clang::FunctionProtoType>(fn);
                    if (
                        result.empty()
                        || incomplete.contains(result)
                        || (prototype && prototype->isVariadic())
                        || (fn->getCallConv() != clang::CC_C && fn->getCallConv() != clang::CC_Win64)
                    ) return {};
                    std::string signature = "[]" + result + "(";
                    if (prototype) for (auto arg : prototype->param_types()) {
                        auto t = type(arg);
                        if (t.empty() || incomplete.contains(t)) return {};
                        signature += (signature.back() == '(' ? "~" : ", ~") + t;
                    }
                    return signature + ")?";
                }
                auto base = type(pointee);
                if (base.empty()) return {};
                return base + (pointee.isConstQualified() || base == "void" ? "*?" : "!*?");
            }
            if (auto* array = context.getAsConstantArrayType(qt)) {
                auto base = type(array->getElementType());
                return base.empty() ? base : base + "[" + std::to_string(array->getSize().getZExtValue()) + "]";
            }
            if (auto* tag = qt->getAsRecordDecl()) return record(tag);
            if (auto* en = qt->getAs<clang::EnumType>()) return type(en->getDecl()->getIntegerType());
            auto* builtin = qt->getAs<clang::BuiltinType>();
            if (!builtin) return {};
            switch (builtin->getKind()) {
                case clang::BuiltinType::Void: return "void";
                case clang::BuiltinType::Bool: return "bool";
                case clang::BuiltinType::Float: return "f32";
                case clang::BuiltinType::Double: return "f64";
                case clang::BuiltinType::Char_U:
                case clang::BuiltinType::Char_S: return "u8";
                case clang::BuiltinType::SChar:
                case clang::BuiltinType::UChar:
                case clang::BuiltinType::Short:
                case clang::BuiltinType::UShort:
                case clang::BuiltinType::Int:
                case clang::BuiltinType::UInt:
                case clang::BuiltinType::Long:
                case clang::BuiltinType::ULong:
                case clang::BuiltinType::LongLong:
                case clang::BuiltinType::ULongLong:
                    return (qt->isSignedIntegerType() ? "i" : "u") + std::to_string(context.getTypeSize(qt));
                default: return {};
            }
        }

        inline bool translate(const std::string& name, const clang::NamedDecl* decl) {
            if (auto* rec = llvm::dyn_cast<clang::RecordDecl>(decl)) return record(rec) == name;
            if (auto* fn = llvm::dyn_cast<clang::FunctionDecl>(decl)) {
                if (!fn->hasWrittenPrototype()) {
                    for (const auto* other : fn->redecls()) {
                        if (!other->hasWrittenPrototype()) continue;
                        fn = other;
                        break;
                    }
                }
                auto result = fn->isNoReturn() ? "^" : type(fn->getDeclaredReturnType());
                if (result.empty() || incomplete.contains(result) || (!fn->hasPrototype() && fn->getNumParams())) return false;
                const auto cc = fn->getType()->castAs<clang::FunctionType>()->getCallConv();
                if (cc != clang::CC_C && cc != clang::CC_Win64) return false;
                std::string parameters;
                std::vector<std::string> description{"function", stableType(result), fn->isVariadic() ? "variadic" : "fixed"};
                for (auto* param : fn->parameters()) {
                    auto t = type(param->getType());
                    if (t.empty() || incomplete.contains(t)) return false;
                    description.push_back(stableType(t));
                    if (!parameters.empty()) parameters += ", ";
                    auto parameter = "arg" + std::to_string(param->getFunctionScopeIndex());
                    while (reserved.contains(parameter)) parameter += '_';
                    parameters += "~" + t + " " + parameter;
                }
                emit(fn, result + " " + name + "(" + parameters + ") {}\n");
                externals[name] = {fn->getNameAsString(), true, fn->isVariadic()};
                descriptions.emplace(name, std::move(description));
            }
            else if (auto* var = llvm::dyn_cast<clang::VarDecl>(decl)) {
                auto t = type(var->getType());
                if (t.empty() || incomplete.contains(t)) return false;
                emit(decl, t + (var->getType().isConstQualified() ? " " : "! ") + name + " = void;\n");
                externals[name] = {var->getNameAsString()};
                descriptions.emplace(name, std::vector<std::string>{"variable", stableType(t),
                    var->getType().isConstQualified() ? "immutable" : "mutable"});
            }
            else if (auto* constant = llvm::dyn_cast<clang::EnumConstantDecl>(decl)) {
                auto t = type(llvm::cast<clang::EnumDecl>(constant->getDeclContext())->getIntegerType());
                if (t.empty()) return false;
                llvm::SmallString<32> number;
                constant->getInitVal().toString(number, 10);
                emit(decl, t + " " + name + " = " + number.str().str() + ";\n");
                descriptions.emplace(name, std::vector<std::string>{"enum constant", stableType(t), number.str().str()});
            }
            else {
                auto* td = llvm::dyn_cast<clang::TypedefNameDecl>(decl);
                auto* en = llvm::dyn_cast<clang::EnumDecl>(decl);
                auto t = td ?
                    type(context.getTypedefType(clang::ElaboratedTypeKeyword::None, std::nullopt, td))
                    : en ?
                        type(en->getIntegerType())
                        : "";
                if (t.empty()) return false;
                emit(decl, "type " + name + " = " + t + ";\n");
            }
            return true;
        }

    public:
        inline explicit HeaderTranslator(clang::ASTContext& context) : context(context) {
            std::vector<const clang::TagDecl*> tags;
            std::vector<const clang::NamedDecl*> renamed;
            std::set<const clang::NamedDecl*> seen;
            const auto add = [&](std::string name, const clang::NamedDecl* decl) {
                if (name.empty()) return;
                if (reservedName(name)) {
                    if (seen.insert(llvm::cast<clang::NamedDecl>(decl->getCanonicalDecl())).second) renamed.push_back(decl);
                }
                else {
                    items[name] = decl;
                    reserved.insert(name);
                }
            };
            std::set<const clang::TagDecl*> visitedTags;
            const auto collectTag = [&](this const auto& collect, const clang::TagDecl* tag) -> void {
                if (!tag || tag->isImplicit() || !visitedTags.insert(tag).second) return;
                if (tag->getIdentifier() && seen.insert(llvm::cast<clang::NamedDecl>(tag->getCanonicalDecl())).second)
                    tags.push_back(tag);
                if (const auto* enumeration = llvm::dyn_cast<clang::EnumDecl>(tag)) {
                    for (const auto* item : enumeration->enumerators()) add(item->getNameAsString(), item);
                } else if (const auto* record = llvm::dyn_cast<clang::RecordDecl>(tag)) {
                    for (const auto* child : record->decls()) collect(llvm::dyn_cast<clang::TagDecl>(child));
                }
            };
            for (const auto* d : context.getTranslationUnitDecl()->decls()) {
                const auto* decl = llvm::dyn_cast<clang::NamedDecl>(d);
                if (!decl || decl->isImplicit()) continue;
                if (const auto* tag = llvm::dyn_cast<clang::TagDecl>(decl)) collectTag(tag);
                else {
                    if (const auto* alias = llvm::dyn_cast<clang::TypedefNameDecl>(decl))
                        if (const auto* tagged = alias->getUnderlyingType()->getAs<clang::TagType>()) collectTag(tagged->getDecl());
                    add(decl->getNameAsString(), decl);
                }
            }
            for (const auto* tag : tags) {
                const auto spelling = unique(std::string(tag->getKindName()) + "_" + tag->getNameAsString(), reserved);
                tagNames.emplace(llvm::cast<clang::TagDecl>(tag->getCanonicalDecl()), spelling);
                items.emplace(spelling, tag);
            }
            for (const auto* decl : renamed) items.emplace(unique(decl->getNameAsString(), reserved), decl);
            for (const auto& keyword : Frontend::cKeywordTypes) keywords.emplace(unique(std::string(keyword.name), reserved), keyword);
        }

        inline void completeNames(std::string_view prefix, std::set<std::string>& names) const {
            for (const auto& [name, declaration] : items) if (Frontend::startsWithIgnoringCase(name, prefix)) names.insert(name);
            for (const auto& [name, keyword] : keywords) if (Frontend::startsWithIgnoringCase(name, prefix)) names.insert(name);
        }

        inline void append(
            const std::set<std::string>& requested,
            Frontend::CNamespace& table,
            Frontend::CImports& imports,
            Backend::CNativeDeclarations& native,
            clang::ASTUnit& unit,
            Frontend::SourceManager& sources,
            Frontend::Interner& names,
            std::vector<Frontend::ProgramFile>& program
        ) {
            table.configured = true;
            std::set<std::string> available;
            for (const auto& name : requested) {
                if (const auto keyword = keywords.find(name); keyword != keywords.end())
                    table.keywords.emplace(names.intern(name), keyword->second);
                else if (auto it = items.find(name); it != items.end()) {
                    if (translate(name, it->second)) {
                        available.insert(name);
                        generated.try_emplace(name, it->second);
                    }
                    else table.unsupported.emplace(names.intern(name), location(it->second));
                }
            }
            if (available.empty()) return;
            const auto& file = sources.add("<C headers>", std::move(source));
            auto lexed = Frontend::lex(file);
            auto parsed = Frontend::parse(file, lexed);
            if (!parsed.diagnostics.empty() || !lexed.diagnostics.empty()) {
                const auto& error = lexed.diagnostics.empty() ? parsed.diagnostics.front() : lexed.diagnostics.front();
                auto next = sourceOrigins.upper_bound(error.range.begin);
                const auto origin = next == sourceOrigins.begin() ? next : std::prev(next);
                throw std::runtime_error(location(origin->second).spelling() + ": could not translate C declaration: " + error.message);
            }
            auto tree = Frontend::lowerAST(file, lexed, parsed, names);
            tree.module->segments.front().symbol = names.intern("<C" + std::to_string(file.id()) + ">");
            for (auto id : tree.declarations) {
                const auto binding = std::visit(
                    [](const auto& d) -> std::optional<Frontend::SpelledName> {
                        if constexpr (requires { d.name; }) return d.name;
                        else if constexpr (std::is_same_v<std::decay_t<decltype(d)>, Frontend::VariableDecl>) return d.declarators.front().name;
                        else return {};
                    },
                    tree.decls[id.index].syntax
                );
                if (!binding) continue;
                auto key = std::string(names.text(binding->symbol));
                const auto origin = location(generated.at(key));
                const auto site = std::pair{file.id(), id.index};
                imports.origins.emplace(site, origin);
                auto& lines = imports.sourceLines[file.id()];
                const auto& node = tree.decls[id.index];
                lines.emplace(node.source.begin, origin);
                if (auto* record = std::get_if<Frontend::TypeDecl>(&node.syntax)) {
                    for (auto child : record->body.members) {
                        const auto* wrapper = std::get_if<Frontend::MemberDecl>(&tree.decls[child.index].syntax);
                        if (wrapper) child = wrapper->declaration;
                        const auto& field = tree.decls[child.index];
                        auto* fields = std::get_if<Frontend::FieldDecl>(&field.syntax);
                        if (!fields || !fields->fields.front().name) continue;
                        auto member = std::string(names.text(fields->fields.front().name->symbol));
                        const auto loc = location(fieldOrigins.at({key, member}));
                        imports.origins.emplace(std::pair{file.id(), child.index}, loc);
                        lines[field.source.begin] = loc;
                        lines[field.source.end] = origin;
                    }
                }
                const auto* cDecl = generated.at(key);
                const Frontend::DeclarationRef translated{file.id(), id};
                auto canonical = translated;
                if (const auto description = descriptions.find(key); description != descriptions.end()) {
                    const auto* record = llvm::dyn_cast<clang::RecordDecl>(cDecl);
                    auto identity = record ? recordIdentity(record)
                        : Frontend::CImports::Identity{"ordinary", cDecl->getNameAsString(), 0, 0};
                    const auto [saved, fresh] = imports.translations.try_emplace(std::move(identity),
                        Frontend::CImports::Translation{translated, origin, description->second});
                    if (saved->second.description == description->second) canonical = saved->second.declaration;
                    else if (!fresh) imports.conflicts.push_back({saved->second.origin, origin, cDecl->getNameAsString(), translated});
                }
                if (const auto* record = llvm::dyn_cast<clang::RecordDecl>(cDecl)) {
                    imports.recordIdentity.emplace(site, canonical);
                    native.records[{file.id(), {canonical.file, canonical.declaration.index}}] = record;
                    std::string name;
                    if (record->getIdentifier())
                        name = std::string(record->getKindName()) + "_" + record->getNameAsString();
                    else {
                        if (const auto* alias = record->getTypedefNameForAnonDecl()) {
                            const auto translated = std::ranges::find_if(items, [&](const auto& entry) {
                                return entry.second->getCanonicalDecl() == alias->getCanonicalDecl();
                            });
                            if (translated != items.end()) name = alias->getNameAsString();
                        }
                    }
                    imports.recordNames.try_emplace({canonical.file, canonical.declaration.index}, std::move(name));
                }
                if (available.contains(key)) table.items.emplace(binding->symbol, canonical);
                if (externals.contains(key)) imports.declarations.emplace(std::pair{file.id(), id.index}, externals.at(key));
                native.declarations.emplace(site, generated.at(key));
            }
            native.units.emplace(file.id(), &unit);
            imports.translatedFiles.insert(file.id());
            program.push_back({std::move(tree), {}});
        }
    };
} // namespace AOO::Boot