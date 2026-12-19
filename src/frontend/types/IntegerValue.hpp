#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace AOO::Frontend {
    struct IntegerValue {
        unsigned width;
        bool signedType;

        inline std::uint64_t mask() const { return UINT64_MAX >> (64 - width); }
        inline std::uint64_t sign() const { return std::uint64_t{1} << (width - 1); }
        inline bool negative(std::uint64_t bits) const { return signedType && (bits & sign()); }
        inline std::uint64_t magnitude(std::uint64_t bits) const { return negative(bits) ? ((std::uint64_t{0} - bits) & mask()) : bits; }
        inline std::uint64_t extend(std::uint64_t bits) const { return negative(bits) ? bits | ~mask() : bits; }

        inline std::uint64_t fromFloat(double value) const {
            if (std::isnan(value)) return 0;
            const auto bound = std::ldexp(1.0, static_cast<int>(width) - static_cast<int>(signedType));
            if (value >= bound) return signedType ? sign() - 1 : mask();
            if (value <= (signedType ? -bound : 0.0)) return signedType ? sign() : 0;
            return (signedType ? static_cast<std::uint64_t>(static_cast<std::int64_t>(value)) : static_cast<std::uint64_t>(value)) & mask();
        }

        template<typename Float>
        inline Float toFloat(std::uint64_t bits) const {
            return signedType ? static_cast<Float>(std::bit_cast<std::int64_t>(extend(bits))) : static_cast<Float>(bits);
        }

        inline std::optional<std::uint64_t> apply(std::string_view op, std::uint64_t a, std::uint64_t b, bool wrapping) const {
            const auto max = mask();
            a &= max;
            if (op == "<<" || op == ">>") {
                if (!wrapping && b >= width) return {};
                b %= width;
                if (op == "<<") return (a << b) & max;
                if (!signedType) return a >> b;
                return (std::bit_cast<std::int64_t>(extend(a)) >> b) & max;
            }
            b &= max;
            if (op == "&") return a & b;
            if (op == "|") return a | b;
            if (op == "^") return a ^ b;
            const bool negA = negative(a), negB = negative(b);
            const auto aa = magnitude(a), bb = magnitude(b);
            if (op == "+" || op == "-") {
                const bool add = op == "+";
                const auto bits = (add ? a + b : a - b) & max;
                const bool overflow = signedType ?
                    (negA == (add ? negB : !negB) && negA != negative(bits))
                    : add ?
                        a > max - b
                        : a < b;
                return overflow && !wrapping ? std::nullopt : std::optional{bits};
            }
            const auto limit = signedType ? (negA == negB ? sign() - 1 : sign()) : max;
            if (op == "*") {
                if (!wrapping && bb && aa > limit / bb) return {};
                return (a * b) & max;
            }
            if (op == "/" || op == "%") {
                if (!bb || (signedType && a == sign() && b == max)) return {};
                const bool negativeResult = op == "/" ? negA != negB : negA;
                const auto magnitudeResult = op == "/" ? aa / bb : aa % bb;
                return (negativeResult ? std::uint64_t{0} - magnitudeResult : magnitudeResult) & max;
            }
            return {};
        }
    };
} // namespace AOO::Frontend