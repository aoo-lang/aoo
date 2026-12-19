#pragma once

#include <filesystem>
#include <set>

#include "AnalysisSession.hpp"

namespace AOO::LSP {
    // Each snapshot records the inputs and the actual search, including
    // a missing input or a higher-priority C header that can appear later.
    struct WatchedInputs {
        bool incomplete = false;

        inline void add(const Boot::SourceInputs& paths, Boot::PathIdentities& identities) {
            for (const auto* list : {&paths.files, &paths.headers, &paths.standardHeaders, &paths.objects})
                for (const auto& path : *list) track(identities.get(path));
            for (const auto& error : paths.errors)
                if (!error.path.empty()) track(identities.get(error.path));
            const auto addDirectory = [&](const auto& directories) {
                for (const auto& [directory, target] : directories) {
                    auto spelling = directory;
                    spelling.make_preferred();
                    sources.insert(spelling);
                    trackParents(spelling);
                    if (!target.empty()) standard.insert(spelling);
                }
            };
            addDirectory(paths.directories());
            addDirectory(paths.directorySpellings());
        }

        inline void add(const Boot::AnalysisSession& session, Boot::PathIdentities& identities) {
            add(session.paths, identities);
            headerDependencies = session.headerDependencies;
        }

        inline bool headerIncluded(const Boot::PathIdentity& path) const {
            return std::ranges::any_of(headerDependencies, [&](const auto& inputs) { return inputs->includes(path); });
        }

        inline bool affected(const Boot::PathIdentity& path, bool directory = false) const {
            return incomplete || files.find(path) || matches(path.absolute, directory) || matches(path.canonical, directory) ||
                std::ranges::any_of(headerDependencies, [&](const auto& inputs) { return inputs->affected(path); });
        }

    private:
        using Path = std::filesystem::path;
        using Paths = std::set<Path, Boot::PathLess>;
        Boot::PathIndex<bool> files;
        Paths spellings, sources, standard, parents;
        std::vector<std::shared_ptr<const Boot::HeaderDependencies>> headerDependencies;

        inline void trackParents(Path path) {
            for (path = path.parent_path(); path.has_relative_path(); path = path.parent_path())
                if (!parents.insert(path).second) break;
        }

        inline void track(const Boot::PathIdentity& identity) {
            files.add(identity, true);
            spellings.insert(identity.absolute);
            trackParents(identity.absolute);
            trackParents(identity.canonical);
        }

        inline bool matches(Path path, bool directory) const {
            const Boot::PathLess less;
            const auto extension = path.extension();
            const auto is = [&](const Path& suffix) { return !less(extension, suffix) && !less(suffix, extension); };
            const bool source = is(".aoo"), header = is(".h");
            if (parents.contains(path) || sources.contains(path)) return true;
            while (path.has_relative_path()) {
                if (spellings.contains(path) || ((source || directory) && sources.contains(path)) ||
                    ((header || directory) && standard.contains(path))) return true;
                path = path.parent_path();
            }
            return false;
        }
    };
} // namespace AOO::LSP