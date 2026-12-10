#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "semanticTypes.hpp"
#include "syntax/literals.hpp"

namespace AOO {
    struct LiteralTyper {
        TypeTable& table;
        std::vector<Diagnostic>& diagnostics;
        SourceRange site;

        inline SemanticTypeID fail(std::string code, std::string message) const {
            diagnostics.push_back({std::move(code), std::move(message), site});
            return TypeTable::error;
        }

        inline SemanticTypeID quoted(std::string_view token, bool character, SemanticTypeID expected) {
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
            if (character && expected != TypeTable::deferred && expected != TypeTable::inferred) element = expected;
            else if (!character && table[container].form == (cString ? TypeForm::Pointer : TypeForm::Array))
                element = table[container].parts.front();
            const auto& encoding = table[table.valueType(element)].name;
            if (encoding != "u8" && encoding != "u16" && encoding != "u32")
                return fail("type.literal-encoding", "Use u8, u16 or u32 for this literal's code units.");
            std::uint64_t units = 0;
            for (auto i = opening + 1; i < closing;) {
                auto scalar = decodeUTF8(token, i);
                i += scalar.width;
                if (!raw && scalar.value == '\\' && i < closing) {
                    const auto escape = token[i++];
                    if (escape == 'x') {
                        if (encoding != "u8") return fail("type.literal-encoding", "A byte escape requires UTF-8.");
                        i += 2;
                        ++units;
                        continue;
                    }
                    if (escape == 'u') {
                        scalar.value = 0;
                        ++i;
                        while (i < closing && token[i] != '}')
                            scalar.value = scalar.value * 16 + detail::literals::hexValue(token[i++]);
                        ++i;
                    }
                    else scalar.value = 0;
                }
                if (encoding == "u32") ++units;
                else if (encoding == "u16") units += scalar.value <= 0xffff ? 1 : 2;
                else units += scalar.value < 0x80 ? 1 : scalar.value < 0x800 ? 2 : scalar.value < 0x10000 ? 3 : 4;
            }
            if (character) {
                if (units != 1) return fail("type.literal-encoding", "The character must fit in one " + encoding + " code unit.");
                return element;
            }
            if (!cString) return table.wrap(TypeForm::Array, element, units);
            auto pointer = table.wrap(TypeForm::Pointer, element);
            return table[expected].form == TypeForm::Nullable ? table.wrap(TypeForm::Nullable, pointer) : pointer;
        }
    };
} // namespace AOO