#pragma once

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace AOO::Boot {
    struct SourceInputs {
        std::vector<std::filesystem::path> files;
        bool failed = false;

        static inline std::string utf8(const std::filesystem::path& path) {
            const auto bytes = path.u8string();
            return {bytes.begin(), bytes.end()};
        }

        inline void addFile(const std::filesystem::path& path) {
            std::error_code error;
            auto key = std::filesystem::weakly_canonical(path, error);
            if (error) key = path.lexically_normal();
            if (knownFiles.insert(key).second) files.push_back(path);
        }

        inline void addDirectory(const std::filesystem::path& root) {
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
                    if (entry.is_directory(statusError)) children.push_back(entry.path());
                    else if (entry.path().extension() == ".aoo" && entry.is_regular_file(statusError)) found.push_back(entry.path());
                    if (statusError) fail(entry.path(), "could not inspect directory entry");
                    it.increment(error);
                }
                if (error) fail(dir, "could not enumerate source directory");
                std::sort(children.rbegin(), children.rend());
                pending.insert(pending.end(), children.begin(), children.end());
            }
            std::sort(found.begin(), found.end());
            for (const auto& path : found) addFile(path);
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