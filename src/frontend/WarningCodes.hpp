#pragma once

#include <algorithm>
#include <iterator>
#include <map>
#include <string>
#include <string_view>

namespace AOO::Frontend {
    struct WarningCode {
        std::string_view code;
        bool unnecessary = false;
    };

    inline constexpr WarningCode warningCodes[] = {
        {"doc.unattached"},
        {"doc.unknown-path"},
        {"flow.never-returns"},
        {"flow.unreachable", true},
        {"link.crt-mismatch"},
        {"link.lld"},
        {"own.redundant-dup"},
        {"own.self-assignment"},
        {"parse.ignored-compiler-identifier", true},
        {"type.redundant-cast"},
        {"type.redundant-void-mutability"},
        {"type.unevaluated-path"},
        {"type.unused-right-operator"},
        {"unused.declaration", true},
        {"unused.import", true},
        {"unused.parameter", true},
        {"unused.variable", true},
    };

    inline const WarningCode* findWarning(std::string_view code) {
        const auto warning = std::ranges::find(warningCodes, code, &WarningCode::code);
        return warning == std::end(warningCodes) ? nullptr : warning;
    }

    struct WarningOptions {
        bool enabledByDefault = true;
        bool asErrors = false;
        std::map<std::string, bool, std::less<>> overrides;

        inline bool enabled(std::string_view code) const {
            const auto entry = overrides.find(code);
            return entry == overrides.end() ? enabledByDefault : entry->second;
        }

        inline void set(const std::string& code, bool enabled) {
            if (code == "all") {
                enabledByDefault = enabled;
                overrides.clear();
            } else if (enabled == enabledByDefault) overrides.erase(code);
            else overrides.insert_or_assign(code, enabled);
        }
    };
} // namespace AOO::Frontend