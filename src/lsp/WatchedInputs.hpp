#pragma once

#include <filesystem>
#include <set>
#include <system_error>

#include "AnalysisSession.hpp"
#include "locations.hpp"

namespace AOO::LSP {
    // A snapshot contains only programs with open documents. Watch their
    // files and search roots, not every source file under the workspace.
    struct WatchedInputs {
        bool incomplete = false;

        inline void add(const Boot::AnalysisSession& session) {
            const auto& paths = session.paths;
            for (const auto& path : paths.files) track(path, files);
            for (const auto& path : paths.headers) track(path, files);
            for (const auto& path : paths.standardHeaders) track(path, files);
            for (const auto& error : paths.errors)
                if (!error.path.empty()) track(error.path, files);
            // The compiler recursively scans ordinary directories for AOO
            // sources only. Shipped library directories also contribute C headers.
            for (const auto& [directory, target] : paths.directories()) {
                sources.insert(directory);
                if (!target.empty()) headers.insert(directory);
            }
            for (const auto& path : *session.headerDiagnostics.lookups) headers.insert(path);
        }

        inline bool affected(const json::Object& params) const {
            const auto* changes = params.getArray("changes");
            if (!changes) return false;
            for (const auto& change : *changes) {
                const auto* item = change.getAsObject();
                if (!item) continue;
                const auto path = filePath(item->getString("uri").value_or(""));
                if (!path) continue;
                if (incomplete || matches(*path)) return true;
                std::error_code error;
                const auto canonical = std::filesystem::weakly_canonical(*path, error);
                if (!error && canonical != *path && matches(canonical)) return true;
            }
            return false;
        }

    private:
        using Path = std::filesystem::path;
        struct Less {
            inline bool operator()(const Path& a, const Path& b) const {
#ifdef _WIN32
                return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
#else
                return a < b;
#endif
            }
        };
        using Paths = std::set<Path, Less>;
        Paths files, sources, headers;

        static inline void track(const Path& path, Paths& paths) {
            paths.insert(path.lexically_normal());
            std::error_code error;
            const auto canonical = std::filesystem::weakly_canonical(path, error);
            if (!error) paths.insert(canonical);
        }

        inline bool matches(Path path) const {
            // Also check ancestors. A newly created subtree can satisfy a
            // missing input directory or a previously failed header lookup.
            const auto extension = path.extension();
            const auto& less = files.key_comp();
            const bool source = !less(extension, ".aoo") && !less(".aoo", extension);
            while (path.has_relative_path()) {
                if (files.contains(path) || headers.contains(path) || (source && sources.contains(path))) return true;
                path = path.parent_path();
            }
            return false;
        }
    };
} // namespace AOO::LSP