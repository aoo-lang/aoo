#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string_view>

#ifdef _WIN32
    #include <icu.h>
#else
    #include <unicode/uchar.h>
    #include <unicode/utf8.h>
#endif

namespace AOO::Frontend {
    struct UTF8Scalar {
        UChar32 value;
        std::size_t width;
    };

    // The ICU iterator consumes at most four bytes to decode one scalar.
    [[nodiscard]] inline UTF8Scalar decodeUTF8(std::string_view bytes, std::size_t offset) noexcept {
        const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data() + offset);
        const auto available = static_cast<std::int32_t>(std::min<std::size_t>(4, bytes.size() - offset));
        std::int32_t length = 0;
        UChar32 scalar;
        U8_NEXT(data, length, available, scalar);
        return {scalar, scalar < 0 ? 1 : static_cast<std::size_t>(length)};
    }

    [[nodiscard]] inline std::size_t utf8ScalarLength(std::string_view bytes, std::size_t offset) noexcept {
        const auto scalar = decodeUTF8(bytes, offset);
        return scalar.value < 0 ? 0 : scalar.width;
    }

    [[nodiscard]] inline bool startsWithIgnoringCase(std::string_view text, std::string_view prefix) noexcept {
        for (std::size_t i = 0, j = 0; j < prefix.size();) {
            if (i == text.size()) return false;
            const auto a = decodeUTF8(text, i), b = decodeUTF8(prefix, j);
            if (a.value < 0 || b.value < 0 || u_foldCase(a.value, U_FOLD_CASE_DEFAULT) != u_foldCase(b.value, U_FOLD_CASE_DEFAULT))
                return false;
            i += a.width;
            j += b.width;
        }
        return true;
    }

    [[nodiscard]] inline std::size_t lineBreakWidth(std::string_view text, std::size_t offset) noexcept {
        if (offset >= text.size()) return 0;
        if (text[offset] == '\n') return 1;
        if (text[offset] == '\r' && offset + 1 < text.size() && text[offset + 1] == '\n') return 2;
        return 0;
    }
} // namespace AOO::Frontend