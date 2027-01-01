#pragma once

#include <algorithm>
#include <cassert>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <llvm/ADT/SmallVector.h>
#include <llvm/Demangle/Demangle.h>
#include <llvm/Object/Archive.h>
#include <llvm/Support/Allocator.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
#include <llvm/Support/StringSaver.h>

#include "TargetOptions.hpp"
#include "WarningCodes.hpp"

namespace AOO::Backend::detail {
    enum struct CRTRequirement { Static, Dynamic, StaticDebug, DynamicDebug };

    inline bool dynamicCRT(CRTRequirement mode) {
        return mode == CRTRequirement::Dynamic || mode == CRTRequirement::DynamicDebug;
    }

    inline bool debugCRT(CRTRequirement mode) {
        return mode == CRTRequirement::StaticDebug || mode == CRTRequirement::DynamicDebug;
    }

    inline const char* crtName(CRTRequirement mode) {
        switch (mode) {
            case CRTRequirement::Static: return "static";
            case CRTRequirement::Dynamic: return "dynamic";
            case CRTRequirement::StaticDebug: return "debug static";
            case CRTRequirement::DynamicDebug: return "debug dynamic";
        }
        return "";
    }

    inline auto linkFileName(llvm::StringRef path) {
        return llvm::sys::path::filename(path, llvm::sys::path::Style::windows);
    }

    inline std::optional<CRTRequirement> requestedCRT(llvm::StringRef name) {
        auto spelling = linkFileName(name).lower();
        if (spelling.ends_with(".lib")) spelling.resize(spelling.size() - 4);
        if (spelling == "libcmt") return CRTRequirement::Static;
        if (spelling == "msvcrt") return CRTRequirement::Dynamic;
        if (spelling == "libcmtd") return CRTRequirement::StaticDebug;
        if (spelling == "msvcrtd") return CRTRequirement::DynamicDebug;
        return {};
    }

    inline bool runtimeLibrary(llvm::StringRef name) {
        constexpr llvm::StringLiteral libraries[]{
            "libcmt.lib", "libcmtd.lib", "msvcrt.lib", "msvcrtd.lib",
            "libvcruntime.lib", "libvcruntimed.lib", "vcruntime.lib", "vcruntimed.lib",
            "libucrt.lib", "libucrtd.lib", "ucrt.lib", "ucrtd.lib",
            "oldnames.lib", "legacy_stdio_definitions.lib", "legacy_stdio_wide_specifiers.lib",
        };
        return std::ranges::any_of(libraries, [&](auto library) { return name.equals_insensitive(library); });
    }

    struct LinkArchiveInput {
        std::string path;
        std::unique_ptr<llvm::MemoryBuffer> bytes;
        std::unique_ptr<llvm::object::Archive> archive;
        bool read = false;

        inline bool contains(llvm::StringRef symbol, llvm::StringRef member) {
            if (!read) {
                read = true;
                if (auto buffer = llvm::MemoryBuffer::getFile(path)) {
                    bytes = std::move(*buffer);
                    auto opened = llvm::object::Archive::create(bytes->getMemBufferRef());
                    if (opened) archive = std::move(*opened);
                    else llvm::consumeError(opened.takeError());
                }
            }
            if (!archive) return false;
            const auto namedMember = [&](const llvm::object::Archive::Child& child) {
                auto name = child.getName();
                if (!name) {
                    llvm::consumeError(name.takeError());
                    return false;
                }
                return linkFileName(*name).equals_insensitive(member);
            };
            auto found = archive->findSym(symbol);
            if (!found) {
                llvm::consumeError(found.takeError());
                return false;
            }
            if (*found && namedMember(**found)) return true;
            // LLD normally demangles C++ symbols in the Loaded line.
            const bool imported = symbol.consume_front("__declspec(dllimport) ");
            for (const auto& entry : archive->symbols()) {
                auto raw = entry.getName();
                if (raw.consume_front("__imp_") != imported || llvm::demangle(raw) != symbol) continue;
                auto child = entry.getMember();
                if (child) {
                    if (namedMember(*child)) return true;
                } else llvm::consumeError(child.takeError());
            }
            return false;
        }
    };

    inline std::string reportLinkDiagnostics(llvm::StringRef log, CRuntime crt, std::ostream& errors,
        const Frontend::WarningOptions& warnings, bool& promoted) {
        const auto warning = [&](std::string_view code) {
            assert(Frontend::findWarning(code) && "Unregistered warning code");
            if (!warnings.enabled(code)) return false;
            promoted |= warnings.asErrors;
            errors << (warnings.asErrors ? "error[" : "warning[") << code << "]: ";
            return true;
        };
        struct Input {
            std::string name;
            std::set<CRTRequirement> runtimes;
        };
        struct Directive {
            llvm::StringRef source, arguments, symbol;
        };
        std::map<std::string, Input> inputs;
        std::map<std::string, std::vector<LinkArchiveInput>> archives;
        std::vector<Directive> selected;
        std::string messages;
        // COFF logs a directive only after admitting the object file. The
        // enclosing Reading line has the archive path, but member lines keep
        // only basenames. Consult the archive index only to resolve collisions.
        while (!log.empty()) {
            auto [line, rest] = log.split('\n');
            log = rest;
            if (line.consume_front("lld-link: Reading ")) {
                if (line.ends_with_insensitive(".lib")) {
                    auto& candidates = archives[linkFileName(line).lower()];
                    if (std::ranges::none_of(candidates, [&](const auto& item) { return item.path == line; }))
                        candidates.push_back({line.str()});
                }
            } else if (line.consume_front("lld-link: Directives: ")) {
                const auto [source, directives] = line.split(": ");
                selected.push_back({source, directives, {}});
            } else if (line.consume_front("lld-link: Loaded ")) {
                if (!selected.empty()) {
                    auto& last = selected.back();
                    if (last.symbol.empty() && line.consume_front(last.source) && line.consume_front(" for "))
                        last.symbol = line;
                }
            } else if (line.consume_front("lld-link: warning: ")) {
                if (warning("link.lld")) errors << line.str() << '\n';
            } else if (!line.starts_with("lld-link: ") || line.starts_with("lld-link: error: ")) {
                if (!line.empty() || !messages.empty()) {
                    messages.append(line.data(), line.size());
                    messages += '\n';
                }
            }
        }

        llvm::BumpPtrAllocator storage;
        llvm::StringSaver strings(storage);
        for (const auto& directive : selected) {
            auto file = directive.source;
            if (file.ends_with(")")) {
                const auto spelling = file.lower();
                auto open = spelling.rfind(".lib(");
                for (auto candidate = open; candidate != std::string::npos && candidate != 0;
                     candidate = spelling.rfind(".lib(", candidate - 1)) {
                    if (!archives.contains(spelling.substr(0, candidate + 4))) continue;
                    open = candidate;
                    break;
                }
                if (open != std::string::npos) {
                    const auto member = file.drop_front(open + 5).drop_back();
                    file = file.take_front(open + 4);
                    if (const auto found = archives.find(file.lower()); found != archives.end()) {
                        auto& candidates = found->second;
                        if (candidates.size() == 1) file = candidates.front().path;
                        else if (!directive.symbol.empty()) {
                            const auto owner = std::ranges::find_if(candidates, [&](auto& archive) {
                                return archive.contains(directive.symbol, member);
                            });
                            if (owner != candidates.end()) file = owner->path;
                        }
                    }
                }
            }
            const auto name = linkFileName(file);
            if (runtimeLibrary(name)) continue;
            const auto found = archives.find(name.lower());
            const auto display = found != archives.end() && found->second.size() > 1 ? file : name;
            llvm::SmallVector<const char*, 16> arguments;
            llvm::cl::TokenizeWindowsCommandLine(directive.arguments, strings, arguments);
            for (const auto* argument : arguments) {
                llvm::StringRef option = argument;
                if (!option.consume_front_insensitive("/defaultlib:") && !option.consume_front_insensitive("-defaultlib:"))
                    continue;
                if (auto runtime = requestedCRT(option)) {
                    auto& entry = inputs.try_emplace(file.lower(), Input{display.str(), {}}).first->second;
                    entry.runtimes.insert(*runtime);
                }
            }
        }

        bool staticInput = false, dynamicInput = false;
        for (const auto& [key, input] : inputs) for (auto requirement : input.runtimes) {
            dynamicInput |= dynamicCRT(requirement);
            staticInput |= !dynamicCRT(requirement);
        }
        const bool mixed = staticInput && dynamicInput;
        const bool dynamic = crt == CRuntime::Dynamic;
        for (const auto& [key, input] : inputs) {
            const auto differs = [&](auto requirement) { return debugCRT(requirement) || dynamicCRT(requirement) != dynamic; };
            if (!mixed && std::ranges::none_of(input.runtimes, differs)) continue;
            if (!warning("link.crt-mismatch")) continue;
            errors << "'" << input.name << "' needs the ";
            bool first = true;
            bool needsDebug = false;
            for (auto requirement : input.runtimes) {
                if (!std::exchange(first, false)) errors << " and ";
                errors << crtName(requirement);
                needsDebug |= debugCRT(requirement);
            }
            errors << " C runtime.";
            if (!mixed) errors << " This program links the " << (dynamic ? "dynamic" : "static") << " one.";
            errors << '\n';
            if (needsDebug)
                errors << "help: Recompile '" << input.name << "' with " << (dynamic ? "/MD" : "/MT") << " to match this program.\n";
            else if (mixed)
                errors << "help: Recompile the inputs to use the same C runtime.\n";
            else
                errors << "help: Add '--crt " << (dynamic ? "static" : "dynamic") << "'.\n";
        }
        return messages;
    }
} // namespace AOO::Backend::detail