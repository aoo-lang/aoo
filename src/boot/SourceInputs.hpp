#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
    #include <windows.h>
#endif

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
        std::string target = "x86_64-windows-msvc";
        std::size_t instantiationDepth = InstantiationLimits::defaultDepth;
        bool noStd = false;
        bool unchecked = false;
    };

    using SourceOverrides = std::map<std::filesystem::path, std::string>;

    struct InputError {
        std::filesystem::path path;
        std::string message;
    };

    struct SourceInputs {
        std::vector<std::filesystem::path> files, headers, objects, standardHeaders;
        std::set<std::size_t> standardFiles;
        std::vector<InputError> errors;

        static inline std::filesystem::path filesystemPath(std::string_view path) {
            return std::filesystem::path(std::u8string(path.begin(), path.end()));
        }

        static inline std::string utf8(const std::filesystem::path& path) {
            const auto bytes = path.u8string();
            return {bytes.begin(), bytes.end()};
        }

        static inline const std::string* replacement(const SourceOverrides& edits, const std::filesystem::path& path) {
            if (edits.empty()) return nullptr;
            if (auto it = edits.find(path); it != edits.end()) return &it->second;
            for (const auto& [file, text] : edits)
                if (samePath(file, path)) return &text;
            return nullptr;
        }

        inline void addInput(const std::filesystem::path& path, const SourceOverrides& edits) {
            std::error_code error;
            if (std::filesystem::is_directory(path, error)) {
                addDirectory(path);
                for (const auto& [file, text] : edits) {
                    if (file.extension() != ".aoo" || std::filesystem::is_regular_file(file, error)) continue;
                    auto relative = std::filesystem::relative(file, path, error);
                    if (!error && !relative.empty() && *relative.begin() != "..") addFile(file);
                }
                return;
            }
            const auto ext = path.extension();
            if (ext == ".aoo") addFile(path);
            else if (ext == ".h" || ext == ".obj" || ext == ".lib") {
                if (!std::filesystem::is_regular_file(path, error) && !(ext == ".h" && replacement(edits, path))) fail(path, "could not read input file");
                else if (ext == ".h") headers.push_back(path);
                else objects.push_back(path);
            }
            else fail(path, "unknown input kind (expected a directory, .aoo, .h, .obj or .lib)");
        }

        inline void collect(const AnalysisOptions& options, const std::filesystem::path& base = {}, const SourceOverrides& edits = {}) {
            for (const auto& file : options.inputFiles) addInput(base / filesystemPath(file), edits);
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

        inline void addFile(const std::filesystem::path& path, bool standard = false) {
            std::error_code error;
            auto key = std::filesystem::weakly_canonical(path, error);
            if (error) key = path.lexically_normal();
            auto [it, added] = knownFiles.try_emplace(key, files.size());
            if (added) files.push_back(path);
            // A shipped file may already be an explicit input with a different spelling.
            if (standard) standardFiles.insert(it->second);
        }

        inline void addDirectory(const std::filesystem::path& root, std::string_view target = {}) {
            std::vector<std::filesystem::path> pending{root};
            std::vector<std::filesystem::path> found;
            while (!pending.empty()) {
                const auto dir = pending.back();
                pending.pop_back();
                std::error_code error;
                const auto key = std::filesystem::canonical(dir, error);
                if (error || !std::filesystem::is_directory(key, error)) {
                    fail(dir, "could not read source directory");
                    continue;
                }
                if (!knownDirectories.emplace(key, target).second) continue;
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
            for (const auto& path : found) addFile(path, !target.empty());
            std::sort(standardHeaders.begin(), standardHeaders.end());
        }

        inline const auto& directories() const { return knownDirectories; }

    private:
        std::map<std::filesystem::path, std::size_t> knownFiles;
        std::set<std::pair<std::filesystem::path, std::string>> knownDirectories;

        inline void fail(const std::filesystem::path& path, std::string_view message) {
            errors.push_back({path, std::string(message)});
        }
    };
} // namespace AOO::Boot