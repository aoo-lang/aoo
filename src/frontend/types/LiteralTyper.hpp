#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "semanticTypes.hpp"
#include "syntax/literals.hpp"

namespace AOO::Frontend {
    struct LiteralTyper {
        TypeTable& table;
        std::vector<Diagnostic>& diagnostics;
        SourceRange site;
        TypedExpression& record;
        bool* explainedError = nullptr;

        enum struct Use { Value, Probe, ConstantProbe };

        inline SemanticTypeID fail(std::string code, std::string message) const {
            if (explainedError) *explainedError = true;
            diagnostics.push_back({std::move(code), std::move(message), site});
            return TypeTable::error;
        }

        inline SemanticTypeID quoted(std::string_view token, bool character, SemanticTypeID expected, Use use = Use::Value,
            std::size_t* encodedLength = nullptr) {
            record.stringSliceLength.reset();
            const char quote = character ? '\'' : '"';
            const auto opening = token.find(quote);
            const auto closing = token.rfind(quote);
            if (opening >= closing) return TypeTable::error;
            const auto prefix = token.substr(0, opening);
            const bool cString = prefix.contains('c');
            const bool raw = prefix.contains('r');
            auto element = table.primitive("u8");
            auto container = expected;
            if (cString && table[container].form == TypeForm::Nullable) container = table[container].parts.front();
            const bool slice = !character && !cString && table[container].form != TypeForm::Array;
            if (slice && table[container].form != TypeForm::Slice) container = table.wrap(TypeForm::Slice, element);
            if (slice && table[table[container].parts.front()].form == TypeForm::Mutable)
                return fail("type.literal-mutability", "The code units of a string literal slice are immutable.");
            if (character && expected != TypeTable::deferred && expected != TypeTable::inferred) element = expected;
            else if (slice || (!character && table[container].form == (cString ? TypeForm::Pointer : TypeForm::Array)))
                element = table[container].parts.front();
            const auto& encoding = table[table.valueType(element)].name;
            if (encoding != "u8" && encoding != "u16" && encoding != "u32")
                return fail("type.literal-encoding", "This literal's code units must use `u8`, `u16`, or `u32`.");
            std::vector<std::uint32_t> codeUnits;
            for (auto i = opening + 1; i < closing;) {
                auto scalar = decodeUTF8(token, i);
                i += scalar.width;
                if (!raw && scalar.value == '\\' && i < closing) {
                    const auto escape = token[i++];
                    if (escape == 'x') {
                        if (encoding != "u8") return fail("type.literal-encoding", "A byte escape requires UTF-8.");
                        if (i + 2 > closing) return TypeTable::error;
                        codeUnits.push_back(16 * detail::literals::hexValue(token[i]) + detail::literals::hexValue(token[i+1]));
                        i += 2;
                        continue;
                    }
                    if (escape == 'u') {
                        scalar.value = 0;
                        ++i;
                        while (i < closing && token[i] != '}')
                            scalar.value = scalar.value * 16 + detail::literals::hexValue(token[i++]);
                        ++i;
                    }
                    else scalar.value = escape == 'n' ? '\n' : escape == 'r' ? '\r' : escape == 't' ? '\t' : escape == '0' ? 0 : escape;
                }
                const auto cp = scalar.value;
                if (encoding == "u32" || (encoding == "u16" && cp <= 0xffff) || cp < 0x80) codeUnits.push_back(cp);
                else if (encoding == "u16") {
                    codeUnits.push_back(0xd800 + ((cp - 0x10000) >> 10));
                    codeUnits.push_back(0xdc00 + ((cp - 0x10000) & 0x3ff));
                } else {
                    const unsigned count = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
                    codeUnits.push_back((count == 2 ? 0xc0 : count == 3 ? 0xe0 : 0xf0) | (cp >> (6 * (count - 1))));
                    for (unsigned i = count - 1; i != 0; --i) codeUnits.push_back(0x80 | ((cp >> (6 * (i - 1))) & 0x3f));
                }
            }
            const auto units = codeUnits.size();
            if (encodedLength) *encodedLength = units;
            if (use != Use::Value) {
                // Probe the receiving shape without interning a value or an
                // array type for a rejected encoding or distribution.
                if (character) return units == 1 && element == expected ? expected : TypeTable::error;
                if (slice) return use == Use::Probe && container == expected ? expected : TypeTable::error;
                const auto& shape = table[container];
                if (cString)
                    return shape.form == TypeForm::Pointer && element == table.valueType(element)
                        ? expected : TypeTable::error;
                return shape.form == TypeForm::Array && (!shape.length || *shape.length == units)
                    ? expected : TypeTable::error;
            }
            if (character) {
                if (units != 1) return fail("type.literal-encoding", "The character must fit in one " + diagnosticCode(encoding) + " code unit.");
                record.constantBits = codeUnits.front();
                return element;
            }
            record.stringUnits = std::move(codeUnits);
            if (!cString) {
                const auto valueType = slice ? container : table.wrap(TypeForm::Array, element, units);
                SemanticType value{TypeForm::ValueArgument, {}, {valueType}};
                for (auto unit : *record.stringUnits) value.elements.append(table.valueArgument(table.valueType(element), unit));
                record.constantValue = table.intern(std::move(value));
            }
            if (slice) {
                record.stringSliceLength = units;
                return container;
            }
            if (!cString) return table.wrap(TypeForm::Array, element, units);
            auto pointer = table.wrap(TypeForm::Pointer, table.valueType(element));
            if (table[expected].form == TypeForm::Nullable) pointer = table.wrap(TypeForm::Nullable, pointer);
            SemanticType value{TypeForm::ValueArgument, {}, {pointer}};
            value.literalAddress = site;
            for (const auto unit : *record.stringUnits) value.elements.append(table.valueArgument(table.valueType(element), unit));
            record.constantValue = table.intern(std::move(value));
            return pointer;
        }
    };
} // namespace AOO::Frontend