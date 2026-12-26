#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <imath/imath.h>
#include <imath/imrat.h>

#include "NumericLiteral.hpp"

namespace AOO::Frontend {
    struct ExactNumber {
        struct Error {
            std::string code;
            std::string message;
            std::string help = {};
        };

        bool floating = false;

        inline ExactNumber() {
            if (!value) throw Error{"type.constant-resource", "Insufficient memory for this literal expression."};
        }

        static inline ExactNumber parse(const NumericLiteral& literal) {
            ExactNumber result;
            result.floating = literal.floating;
            const auto marker = literal.base == 16 ? 'p' : 'e';
            const auto split = literal.digits.find(marker);
            auto significand = literal.digits.substr(0, split);
            const auto point = significand.find('.');
            const auto fraction = point == std::string::npos ? 0 : significand.size() - point - 1;
            if (point != std::string::npos) significand.erase(point, 1);
            check(mp_int_read_string(result.numerator(), literal.base, significand.c_str()));
            if (!result.sign()) return result;

            std::int64_t exponent = 0;
            if (split != std::string::npos) {
                auto exp = std::string_view(literal.digits).substr(split + 1);
                if (exp.starts_with('+')) exp.remove_prefix(1);
                const auto parsed = std::from_chars(exp.data(), exp.data() + exp.size(), exponent);
                if (parsed.ec != std::errc{} || exponent < -maxPower || exponent > maxPower) resourceLimit();
            }
            exponent -= static_cast<std::int64_t>(fraction) * (literal.base == 16 ? 4 : 1);
            if (exponent) {
                const bool binary = literal.base == 16;
                if (exponent < -maxPower || exponent > maxPower) resourceLimit();
                const auto magnitude = static_cast<mp_small>(exponent < 0 ? -exponent : exponent);
                auto part = exponent < 0 ? result.denominator() : result.numerator();
                if (binary) check(mp_int_mul_pow2(part, magnitude, part));
                else {
                    ExactNumber factor;
                    check(mp_int_expt_value(10, magnitude, factor.numerator()));
                    check(mp_int_mul(part, factor.numerator(), part));
                }
                check(mp_rat_reduce(result.value.get()));
            }
            return result;
        }

        inline int sign() const { return mp_int_compare_zero(numerator()); }
        inline bool integral() const { return mp_rat_is_integer(value.get()); }

        inline void negate() {
            if (floating && !sign()) negativeZero = !negativeZero;
            check(mp_rat_neg(value.get(), value.get()));
        }

        inline bool compare(const ExactNumber& other, std::string_view op) const {
            const auto order = mp_rat_compare(value.get(), other.value.get());
            if (op == "==") return order == 0;
            if (op == "!=") return order != 0;
            if (op == "<") return order < 0;
            if (op == "<=") return order <= 0;
            if (op == ">") return order > 0;
            return order >= 0;
        }

        inline void apply(std::string_view op, const ExactNumber& other) {
            const auto a = value.get();
            const auto b = other.value.get();
            floating |= other.floating;
            if ((op == "/" || op == "%") && !other.sign())
                throw Error{"type.literal-zero", "Division or remainder by zero in a literal expression."};
            const bool negativeLeft = sign() < 0 || negativeZero;
            const bool negativeRight = other.sign() < 0 || other.negativeZero;
            if (op == "+") check(mp_rat_add(a, b, a));
            else if (op == "-") check(mp_rat_sub(a, b, a));
            else if (op == "*") check(mp_rat_mul(a, b, a));
            else if (op == "/") check(mp_rat_div(a, b, a));
            else {
                if (!integral() || !other.integral())
                    throw Error{"type.literal-integer", "This operator requires operands with integer values."};
                if (op == "%") check(mp_int_div(numerator(), other.numerator(), nullptr, numerator()));
                else if (op == "<<" || op == ">>") shift(other, op == "<<");
                else bitwise(other, op);
            }
            negativeZero = floating && !sign() && ((op == "*" || op == "/") ?
                negativeLeft != negativeRight
                : op == "+" ?
                    negativeLeft && negativeRight
                    : op == "-" ?
                        negativeLeft && !negativeRight
                        : false);
        }

        inline std::optional<std::uint64_t> integerBits(unsigned width, bool signedType) const {
            if (!integral() || (sign() < 0 && !signedType) || mp_int_count_bits(numerator()) > static_cast<int>(width)) return {};
            auto magnitude = magnitude64(numerator());
            if (signedType) {
                const auto boundary = std::uint64_t{1} << (width - 1);
                if (sign() < 0 ? magnitude > boundary : magnitude >= boundary) return {};
            }
            if (sign() >= 0) return magnitude;
            const auto mask = UINT64_MAX >> (64 - width);
            return (std::uint64_t{0} - magnitude) & mask;
        }

        // Return the IEEE encoding directly so rounding happens once, including at the subnormal boundary.
        inline std::optional<std::uint64_t> floatBits(unsigned width) const {
            if (!sign()) return static_cast<std::uint64_t>(negativeZero) << (width - 1);
            const int fractionBits = width == 32 ? 23 : 52;
            const int bias = width == 32 ? 127 : 1023;
            const int minimumExponent = 1 - bias;
            int exponent = mp_int_count_bits(numerator()) - mp_int_count_bits(denominator());
            if (exponent > bias + 1 || exponent < minimumExponent - fractionBits - 1) return {};

            ExactNumber scaled;
            check(mp_rat_abs(value.get(), scaled.value.get()));
            auto n = scaled.numerator(), d = scaled.denominator();
            ExactNumber power;
            if (exponent >= 0) {
                check(mp_int_mul_pow2(d, exponent, power.numerator()));
                if (mp_int_compare(n, power.numerator()) < 0) --exponent;
            }
            else {
                check(mp_int_mul_pow2(n, -exponent, power.numerator()));
                if (mp_int_compare(power.numerator(), d) < 0) --exponent;
            }
            if (exponent > bias) return {};
            exponent = std::max(exponent, minimumExponent);
            const int shift = fractionBits - exponent;
            if (shift >= 0) check(mp_int_mul_pow2(n, shift, n));
            else check(mp_int_mul_pow2(d, -shift, d));

            ExactNumber quotient, remainder;
            check(mp_int_div(n, d, quotient.numerator(), remainder.numerator()));
            check(mp_int_mul_pow2(remainder.numerator(), 1, remainder.numerator()));
            const auto halfway = mp_int_compare(remainder.numerator(), d);
            auto significand = magnitude64(quotient.numerator());
            if (halfway > 0 || (halfway == 0 && (significand & 1))) ++significand;
            if (!significand) return {};
            const auto hidden = std::uint64_t{1} << fractionBits;
            if (significand == 2 * hidden) {
                significand = hidden;
                if (++exponent > bias) return {};
            }
            const auto signBit = static_cast<std::uint64_t>(sign() < 0) << (width - 1);
            if (significand < hidden) return signBit | significand;
            return signBit | (static_cast<std::uint64_t>(exponent + bias) << fractionBits) | (significand - hidden);
        }

    private:
        bool negativeZero = false;
        std::unique_ptr<mpq_t, decltype(&mp_rat_free)> value{mp_rat_alloc(), mp_rat_free};
        // Bound expansion from a compact exponent or shift count before allocating its limbs.
        static inline constexpr mp_small maxPower = 1 << 20;

        inline mp_int numerator() const { return mp_rat_numer_ref(value.get()); }
        inline mp_int denominator() const { return mp_rat_denom_ref(value.get()); }

        [[noreturn]] static inline void resourceLimit() {
            throw Error{"type.constant-resource", "The exponent or shift is too large to materialize during exact evaluation."};
        }
        static inline void check(mp_result status) {
            if (status != MP_OK) throw Error{"type.constant-resource", mp_error_string(status)};
        }

        static inline std::uint64_t magnitude64(mp_int integer) {
            unsigned char bytes[8]{};
            const auto size = mp_int_unsigned_len(integer);
            check(mp_int_to_unsigned(integer, bytes, std::min(size, 8)));
            std::uint64_t result = 0;
            for (int i = 0; i < size; ++i) result = (result << 8) | bytes[i];
            return result;
        }

        inline void shift(const ExactNumber& other, bool left) {
            if (other.sign() < 0) throw Error{"type.literal-shift", "A shift count must be nonnegative."};
            if (!sign()) return;
            if (!left && mp_int_compare_value(other.numerator(), mp_int_count_bits(numerator())) >= 0) {
                check(mp_int_set_value(numerator(), sign() < 0 ? -1 : 0));
                return;
            }
            mp_small count;
            if (mp_int_to_int(other.numerator(), &count) != MP_OK || (left && count > maxPower)) resourceLimit();
            if (left) check(mp_int_mul_pow2(numerator(), count, numerator()));
            else {
                ExactNumber remainder;
                const bool negative = sign() < 0;
                check(mp_int_div_pow2(numerator(), count, nullptr, remainder.numerator()));
                check(mp_int_div_pow2(numerator(), count, numerator(), nullptr));
                if (negative && remainder.sign()) check(mp_int_sub_value(numerator(), 1, numerator()));
            }
        }

        inline void bitwise(const ExactNumber& other, std::string_view op) {
            const int leftBytes = mp_int_binary_len(numerator());
            const int rightBytes = mp_int_binary_len(other.numerator());
            const int size = std::max(leftBytes, rightBytes);
            std::vector<unsigned char> left(size, sign() < 0 ? 0xff : 0);
            std::vector<unsigned char> right(size, other.sign() < 0 ? 0xff : 0);
            check(mp_int_to_binary(numerator(), left.data() + size - leftBytes, leftBytes));
            check(mp_int_to_binary(other.numerator(), right.data() + size - rightBytes, rightBytes));
            for (int i = 0; i < size; ++i) {
                if (op == "&") left[i] &= right[i];
                else if (op == "|") left[i] |= right[i];
                else left[i] ^= right[i];
            }
            check(mp_int_read_binary(numerator(), left.data(), size));
        }
    };
} // namespace AOO::Frontend