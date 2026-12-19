#pragma once

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

#include "AnalysisSession.hpp"
#include "Workspace.hpp"
#include "locations.hpp"

namespace AOO::LSP {
    struct SourceLocations {
        const WorkspaceInputs& workspace;
        const Boot::AnalysisSession& session;
        const std::string& primary;
        Boot::PathIdentities& identities;
        std::map<Frontend::FileID, std::string> uris{};
        Frontend::SourceManager headers{};
        std::map<std::filesystem::path, const Frontend::SourceFile*> headerFiles{};

        struct Location {
            std::string uri;
            json::Object range;
        };

        inline Location header(const Frontend::CLocation& at, std::string_view name = {}) {
            if (at.file.empty() || at.file.starts_with('<')) return {primary, point()};
            const auto path = SourceInputs::filesystemPath(at.file);
            auto [it, fresh] = headerFiles.try_emplace(path, nullptr);
            if (fresh) {
                if (const auto* text = workspace.edits.find(path, &identities)) it->second = &headers.add(at.file, *text);
                else it->second = headers.load(path);
            }
            const auto* file = it->second;
            const auto line = at.line ? at.line - 1 : 0, column = at.column ? at.column - 1 : 0;
            const auto uri = workspace.uriFor(path, identities);
            if (!file) return {uri, point(line, column)};
            // Clang columns count bytes. Convert both ends using the actual header.
            auto offset = std::min(file->lineStart(line) + column, file->bytes().size());
            auto end = offset;
            if (!name.empty() && file->bytes().substr(offset, name.size()) == name) end += name.size();
            else if (offset < file->bytes().size() && !Frontend::lineBreakWidth(file->bytes(), offset)) end += Frontend::decodeUTF8(file->bytes(), offset).width;
            return {uri, range(*file, offset, end)};
        }

        inline Location location(Frontend::SourceRange at, bool identifier = false) {
            if (auto* origin = session.imports.origin(at)) {
                auto bytes = session.sources.file(at.file).bytes();
                return header(*origin, identifier ? bytes.substr(at.begin, at.end - at.begin) : std::string_view{});
            }
            const auto& file = session.sources.file(at.file);
            auto [it, fresh] = uris.try_emplace(at.file);
            if (fresh) it->second = file.path().starts_with('<') ? primary : workspace.uriFor(SourceInputs::filesystemPath(file.path()), identities);
            return {it->second, range(file, at.begin, at.end)};
        }
    };
} // namespace AOO::LSP