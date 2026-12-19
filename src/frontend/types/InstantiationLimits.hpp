#pragma once

#include <cstddef>
#include <cstdint>

namespace AOO::Frontend {
    struct InstantiationLimits {
        static constexpr std::size_t defaultDepth = 256;
        static constexpr std::size_t count = 65536;
        static constexpr unsigned stackSize = 256 * 1024 * 1024;
        // A single instantiation can still descend through 1,024 syntax levels.
        static constexpr unsigned stackReserve = 48 * 1024 * 1024;
        static inline thread_local std::uintptr_t stackStart = 0;

        static inline bool stackAvailable() {
            const char marker = 0;
            const auto here = reinterpret_cast<std::uintptr_t>(&marker);
            if (!stackStart) return true;
            const auto used = stackStart > here ? stackStart - here : here - stackStart;
            // Keep the second half of the reservation free.
            return used < stackSize / 2 - stackReserve;
        }
    };
} // namespace AOO::Frontend