#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "source.hpp"

namespace AOO::Frontend {
    inline std::string_view lineIndent(std::string_view source, std::size_t offset) {
        const auto newline = offset ? source.rfind('\n', offset - 1) : source.npos;
        auto line = source.substr(newline == source.npos ? 0 : newline + 1);
        return line.substr(0, line.find_first_not_of(" \t"));
    }

    // Insert complete statements within a braced body. Use an existing item's
    // indentation when the body already has one on its own line.
    inline DiagnosticEdit appendBodyItems(std::string_view source, SourceRange body,
        std::optional<std::size_t> example, const std::vector<std::string>& items) {
        const auto close = body.end - 1;
        const auto newline = source.contains("\r\n") ? "\r\n" : "\n";
        const auto base = lineIndent(source, close);
        const auto lastLF = close ? source.rfind('\n', close - 1) : source.npos;
        const auto lineStart = lastLF == source.npos ? 0 : lastLF + 1;
        const bool ownLine = lineStart + base.size() == close;
        std::string indent(ownLine ? base : lineIndent(source, body.begin));
        const auto exampleIndent = example ? lineIndent(source, *example) : std::string_view{};
        if (exampleIndent.starts_with(indent) && exampleIndent.size() > indent.size()) indent = exampleIndent;
        else indent += source.contains("\n\t") || indent.contains('\t') ? "\t" : "    ";
        std::string replacement;
        if (!ownLine) replacement += newline;
        for (const auto& item : items) replacement += indent + item + newline;
        if (!ownLine) replacement += lineIndent(source, body.begin);
        const auto at = ownLine ? lineStart : close;
        return {{body.file, at, at}, std::move(replacement)};
    }
} // namespace AOO::Frontend