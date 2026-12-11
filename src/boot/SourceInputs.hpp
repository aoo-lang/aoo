#pragma once

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _WIN32
    #include <windows.h>
#endif

namespace AOO::Boot {
    struct SourceInputs {
        std::vector<std::filesystem::path> files, headers, objects, standardHeaders;
        std::set<std::filesystem::path> standardFiles;
        bool failed = false;

        static inline std::filesystem::path filesystemPath(std::string_view path) {
            return std::filesystem::path(std::u8string(path.begin(), path.end()));
        }

        static inline std::string utf8(const std::filesystem::path& path) {
            const auto bytes = path.u8string();
            return {bytes.begin(), bytes.end()};
        }

        inline void addInput(const std::filesystem::path& path) {
            std::error_code error;
            if (std::filesystem::is_directory(path, error)) {
                addDirectory(path);
                return;
            }
            const auto ext = path.extension();
            if (ext == ".aoo") addFile(path);
            else if (ext == ".h" || ext == ".obj" || ext == ".lib") {
                if (!std::filesystem::is_regular_file(path, error)) fail(path, "could not read input file");
                else if (ext == ".h") headers.push_back(path);
                else objects.push_back(path);
            }
            else fail(path, "unknown input kind (expected a directory, .aoo, .h, .obj or .lib)");
        }

        static inline bool samePath(const std::filesystem::path& a, const std::filesystem::path& b) {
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
            if (knownFiles.insert(key).second) {
                files.push_back(path);
                if (standard) standardFiles.insert(path);
            }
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
                if (!knownDirectories.insert(key).second) continue;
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

    private:
        std::set<std::filesystem::path> knownFiles;
        std::set<std::filesystem::path> knownDirectories;

        inline void fail(const std::filesystem::path& path, std::string_view message) {
            std::cerr << utf8(path) << ": error: " << message << '\n';
            failed = true;
        }
    };
} // namespace AOO::Boot