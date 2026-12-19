#pragma once

#include <cstddef>
#include <string_view>

#include "utf8.hpp"

namespace AOO::Frontend::detail {
    namespace literals {
        inline constexpr bool isPrefix(char byte) {
            return byte == 'c' || byte == 'f' || byte == 'r';
        }

        inline constexpr int hexValue(char byte) {
            if (byte >= '0' && byte <= '9') return byte - '0';
            if (byte >= 'a' && byte <= 'f') return byte - 'a' + 10;
            if (byte >= 'A' && byte <= 'F') return byte - 'A' + 10;
            return -1;
        }

        inline std::size_t fenceEnd(std::string_view input, std::size_t at) {
            while (at < input.size() && input[at] == '#') ++at;
            return at;
        }

        inline std::size_t findQuoteOnLine(std::string_view input, std::size_t at, char quote) {
            while (at < input.size() && lineBreakWidth(input, at) == 0) {
                if (input[at] == quote) return at;
                if (input[at] == '\\' && at + 1 < input.size() && lineBreakWidth(input, at + 1) == 0) ++at;
                ++at;
            }
            return std::string_view::npos;
        }

        inline bool looksLikeLiteralEnd(std::string_view input, std::size_t at) {
            while (at < input.size() && (input[at] == ' ' || input[at] == '\t')) ++at;
            return at == input.size()
                || lineBreakWidth(input, at) != 0
                || std::string_view{",;:)]}.+-*/%<>=!&|^?"}.contains(input[at]);
        }
    }
} // namespace AOO::Frontend::detail