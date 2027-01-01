#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
    #include <windows.h>
#endif
#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/Support/FileSystem.h>

#include "TargetOptions.hpp"
#include "WarningCodes.hpp"
#include "types/InstantiationLimits.hpp"

namespace AOO::Boot {
    enum struct Stage {
        Token,
        CST,
        AST,
        Names,
        Types,
        MIR,
        IR,
        Assembly,
        Object,
        Executable
    };

    struct AnalysisOptions {
        std::vector<std::string> inputFiles, literals, includePaths, definitions, excludedModules;
        std::set<std::string, std::less<>> buildFlags;
        std::map<std::string, std::string, std::less<>> buildOptions;
        std::string target = "x86_64-windows-msvc";
        std::optional<CRuntime> crt;
        std::size_t instantiationDepth = Frontend::InstantiationLimits::defaultDepth;
        bool noStd = false;
        bool unchecked = false;
        Frontend::WarningOptions warnings;
    };

    struct PathLess {
        inline bool operator()(const std::filesystem::path& a, const std::filesystem::path& b) const {
#ifdef _WIN32
            return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
#else
            return a < b;
#endif
        }
    };

    struct PathIdentity {
        std::filesystem::path absolute, canonical;
        std::optional<llvm::sys::fs::UniqueID> id;
        llvm::sys::fs::file_type type = llvm::sys::fs::file_type::status_error;

        inline bool directory() const { return type == llvm::sys::fs::file_type::directory_file; }
        inline bool regular() const { return type == llvm::sys::fs::file_type::regular_file; }

        inline bool sameFile(const PathIdentity& other) const {
            const PathLess less;
            return (id && id == other.id) ||
                (!less(canonical, other.canonical) && !less(other.canonical, canonical));
        }

        inline explicit PathIdentity(const std::filesystem::path& path) {
            std::error_code error;
            absolute = std::filesystem::absolute(path, error).lexically_normal();
            if (error) absolute = path.lexically_normal();
            absolute.make_preferred();
            canonical = std::filesystem::weakly_canonical(absolute, error);
            if (error) canonical = absolute;
            canonical.make_preferred();
            llvm::sys::fs::file_status status;
            const auto bytes = absolute.u8string();
            if (!llvm::sys::fs::status(std::string(bytes.begin(), bytes.end()), status)) {
                type = status.type();
                if (llvm::sys::fs::exists(status)) id = status.getUniqueID();
            }
        }
    };

    struct PathIdentities {
        inline const PathIdentity& get(const std::filesystem::path& path) {
            return entries.try_emplace(path, path).first->second;
        }
        inline const PathIdentity* find(const std::filesystem::path& path) const {
            const auto it = entries.find(path);
            return it == entries.end() ? nullptr : &it->second;
        }
        inline std::size_t size() const { return entries.size(); }
    private:
        std::map<std::filesystem::path, PathIdentity> entries;
    };

    template <typename Value>
    struct PathIndex {
        inline void add(const PathIdentity& path, const Value& value) {
            paths.try_emplace(path.canonical, value);
            if (path.id) ids.try_emplace(*path.id, value);
        }

        inline const Value* find(const PathIdentity& path) const {
            const auto byPath = paths.find(path.canonical);
            const auto byID = path.id ? ids.find(*path.id) : ids.end();
            if (byPath == paths.end()) return byID == ids.end() ? nullptr : &byID->second;
            if (byID == ids.end()) return &byPath->second;
            return &std::min(byPath->second, byID->second);
        }

    private:
        std::map<std::filesystem::path, Value, PathLess> paths;
        std::map<llvm::sys::fs::UniqueID, Value> ids;
    };

    struct SourceOverrides {
        using Text = std::shared_ptr<const std::string>;

        inline void add(const std::filesystem::path& path, const PathIdentity& identity, const Text& text) {
            if (files.try_emplace(path, text).second) paths.add(identity, path);
        }
        inline auto begin() const { return files.begin(); }
        inline auto end() const { return files.end(); }
        inline bool empty() const { return files.empty(); }
        inline const std::string* find(const std::filesystem::path& path, PathIdentities* identities = nullptr) const {
            if (files.empty()) return nullptr;
            if (auto it = files.find(path); it != files.end()) return it->second.get();
            const auto* alias = identities ? paths.find(identities->get(path)) : paths.find(PathIdentity(path));
            return alias ? files.at(*alias).get() : nullptr;
        }

    private:
        std::map<std::filesystem::path, Text> files;
        PathIndex<std::filesystem::path> paths;
    };

    struct InputError {
        std::filesystem::path path;
        std::string message;
    };

    struct SourceInputs {
        std::vector<std::filesystem::path> files, headers, objects, standardHeaders;
        std::set<std::size_t> standardFiles;
        std::vector<InputError> errors;
        std::size_t directoryScans = 0;

        static inline std::filesystem::path filesystemPath(std::string_view path) {
            return std::filesystem::path(std::u8string(path.begin(), path.end()));
        }

        static inline std::string utf8(const std::filesystem::path& path) {
            const auto bytes = path.u8string();
            return {bytes.begin(), bytes.end()};
        }

        static inline const std::string* replacement(const SourceOverrides& edits, const std::filesystem::path& path) {
            return edits.find(path);
        }

        inline void addInput(const std::filesystem::path& path, const SourceOverrides& edits, PathIdentities* identities = nullptr,
            llvm::function_ref<void()> check = {}) {
            if (check) check();
            std::error_code error;
            if (std::filesystem::is_directory(path, error)) {
                addDirectory(path, {}, identities, check);
                for (const auto& [file, text] : edits) {
                    if (file.extension() != ".aoo" || std::filesystem::is_regular_file(file, error)) continue;
                    auto relative = std::filesystem::relative(file, path, error);
                    if (!error && !relative.empty() && *relative.begin() != "..") addFile(file, false, identities);
                }
                return;
            }
            const auto ext = path.extension();
            if (ext == ".aoo") addFile(path, false, identities);
            else if (ext == ".h" || ext == ".obj" || ext == ".lib") {
                if (!std::filesystem::is_regular_file(path, error) && !(ext == ".h" && edits.find(path, identities))) fail(path, "could not read input file");
                else if (ext == ".h") headers.push_back(path);
                else objects.push_back(path);
            }
            else fail(path, "unknown input kind (expected a directory, .aoo, .h, .obj or .lib)");
        }

        inline void collect(const AnalysisOptions& options, const std::filesystem::path& base = {}, const SourceOverrides& edits = {},
            PathIdentities* identities = nullptr, llvm::function_ref<void()> check = {}) {
            for (const auto& file : options.inputFiles) addInput(base / filesystemPath(file), edits, identities, check);
        }

        static inline bool samePath(const std::filesystem::path& a, const std::filesystem::path& b) {
            if (a == b) return true;
            std::error_code error;
            if (std::filesystem::equivalent(a, b, error)) return true;
            const auto left = std::filesystem::weakly_canonical(std::filesystem::absolute(a)).lexically_normal();
            const auto right = std::filesystem::weakly_canonical(std::filesystem::absolute(b)).lexically_normal();
#ifdef _WIN32
            return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
            return left == right;
#endif
        }

        inline bool contains(const std::filesystem::path& path) const {
            const auto same = [&](const auto& input) { return samePath(path, input); };
            return std::ranges::any_of(files, same) || std::ranges::any_of(headers, same) || std::ranges::any_of(standardHeaders, same) || std::ranges::any_of(objects, same);
        }

        inline void addFile(const std::filesystem::path& path, bool standard = false, PathIdentities* identities = nullptr) {
            std::error_code error;
            auto key = identities ? identities->get(path).canonical : std::filesystem::weakly_canonical(path, error);
            if (error) key = path.lexically_normal();
            auto [it, added] = knownFiles.try_emplace(key, files.size());
            if (added) files.push_back(path);
            // A shipped file may already be an explicit input with a different spelling.
            if (standard) standardFiles.insert(it->second);
        }

        inline void addDirectory(const std::filesystem::path& root, std::string_view target = {}, PathIdentities* identities = nullptr,
            llvm::function_ref<void()> check = {}) {
            std::vector<std::filesystem::path> pending{root};
            std::vector<std::filesystem::path> found;
            while (!pending.empty()) {
                if (check) check();
                const auto dir = pending.back();
                pending.pop_back();
                std::error_code error;
                const auto key = std::filesystem::canonical(dir, error);
                if (error || !std::filesystem::is_directory(key, error)) {
                    fail(dir, "could not read source directory");
                    continue;
                }
                directoryAliases.emplace(dir.lexically_normal(), target);
                if (!knownDirectories.emplace(key, target).second) continue;
                ++directoryScans;
                std::vector<std::filesystem::path> children;
                std::filesystem::directory_iterator it(dir, error), end;
                while (!error && it != end) {
                    const auto& entry = *it;
                    std::error_code statusError;
                    if (entry.is_directory(statusError)) {
                        if (target.empty() || dir.filename() != "targets" || utf8(entry.path().filename()) == target)
                            children.push_back(entry.path());
                    }
                    else if (!target.empty() && entry.path().extension() == ".h" && entry.is_regular_file(statusError))
                        standardHeaders.push_back(entry.path());
                    else if (entry.path().extension() == ".aoo" && entry.is_regular_file(statusError)) found.push_back(entry.path());
                    if (statusError) fail(entry.path(), "could not inspect directory entry");
                    it.increment(error);
                }
                if (error) fail(dir, "could not enumerate source directory");
                std::sort(children.rbegin(), children.rend());
                pending.insert(pending.end(), children.begin(), children.end());
            }
            std::sort(found.begin(), found.end());
            for (const auto& path : found) {
                if (check) check();
                addFile(path, !target.empty(), identities);
            }
            std::sort(standardHeaders.begin(), standardHeaders.end());
        }

        inline const auto& directories() const { return knownDirectories; }
        inline const auto& directorySpellings() const { return directoryAliases; }

    private:
        std::map<std::filesystem::path, std::size_t> knownFiles;
        std::set<std::pair<std::filesystem::path, std::string>> knownDirectories;
        std::set<std::pair<std::filesystem::path, std::string>> directoryAliases;

        inline void fail(const std::filesystem::path& path, std::string_view message) {
            errors.push_back({path, std::string(message)});
        }
    };
} // namespace AOO::Boot