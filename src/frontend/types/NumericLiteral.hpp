#pragma once

#include <string>
#include <string_view>

#include "builtinNames.hpp"

namespace AOO::Frontend {
    struct NumericLiteral {
        int base = 10;
        std::string digits;
        std::string_view suffix;
        bool floating;

        inline NumericLiteral(std::string_view token, bool floating) : floating(floating) {
            if (token.starts_with("0x")) base = 16;
            if (token.starts_with("0b")) base = 2;
            if (token.starts_with("0o")) base = 8;
            if (base != 10) token.remove_prefix(2);
            for (const auto item : detail::integerSuffixes)
                if (token.ends_with(item)) suffix = item;
            if (floating)
                for (const auto item : detail::floatSuffixes)
                    if (token.ends_with(item)) suffix = item;
            token.remove_suffix(suffix.size());
            for (char c : token)
                if (c != '\'') digits += c;
        }
    };
} // namespace AOO::Frontend