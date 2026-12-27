#pragma once

#include <optional>

namespace AOO {
    enum struct CRuntime { Static, Dynamic };
    enum struct WindowsSubsystem { Console, Windows };
    enum struct LinkOutput { None, Executable, DynamicLibrary };

    inline CRuntime effectiveCRuntime(std::optional<CRuntime> requested, LinkOutput output) {
        return requested.value_or(output == LinkOutput::DynamicLibrary ? CRuntime::Dynamic : CRuntime::Static);
    }
} // namespace AOO