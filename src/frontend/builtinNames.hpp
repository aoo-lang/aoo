#pragma once

#include <algorithm>
#include <iterator>
#include <string_view>

namespace AOO::Frontend::detail {
    inline constexpr std::string_view integerSuffixes[] = {
        "u8",
        "u16",
        "u32",
        "u64",
        "usize",
        "i8",
        "i16",
        "i32",
        "i64",
        "isize",
    };

    inline constexpr std::string_view floatSuffixes[] = {"f32", "f64"};

    inline bool isPrimitiveTypeName(std::string_view name) {
        return name == "bool"
            || std::ranges::find(integerSuffixes, name) != std::end(integerSuffixes)
            || std::ranges::find(floatSuffixes, name) != std::end(floatSuffixes);
    }
} // namespace AOO::Frontend::detail