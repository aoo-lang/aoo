#pragma once

#include "SourceInputs.hpp"

namespace AOO::Boot {
    // Keep this separately from clang's state: published editor snapshots can
    // share paths even after the corresponding AST has been evicted.
    struct HeaderDependencies {
        inline void lookup(const PathIdentity& path) {
            files.add(path, true);
            spellings.insert(path.absolute);
            parents.insert(path.absolute);
            parents.insert(path.canonical);
            addParents(path.absolute);
            addParents(path.canonical);
        }

        inline void directory(const PathIdentity& path) {
            parents.insert(path.absolute);
            parents.insert(path.canonical);
            addParents(path.absolute);
            addParents(path.canonical);
        }

        inline void include(const PathIdentity& path) { included.add(path, true); }
        inline bool includes(const PathIdentity& path) const { return included.find(path); }

        inline bool affected(const PathIdentity& path) const {
            return files.find(path) || matches(path.absolute) || matches(path.canonical);
        }

    private:
        using Path = std::filesystem::path;
        PathIndex<bool> files, included;
        std::set<Path, PathLess> spellings, parents;

        inline void addParents(Path path) {
            for (path = path.parent_path(); path.has_relative_path(); path = path.parent_path())
                if (!parents.insert(path).second) break;
        }

        inline bool matches(Path path) const {
            if (parents.contains(path)) return true;
            while (path.has_relative_path()) {
                if (spellings.contains(path)) return true;
                path = path.parent_path();
            }
            return false;
        }
    };
} // namespace AOO::Boot