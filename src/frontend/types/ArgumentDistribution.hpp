#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace AOO::Frontend {
    struct ArgumentSlot {
        bool pack = false;
        bool optional = false;
        std::optional<std::size_t> length{};
        // An expanded runtime parameter takes its defaults as a whole.
        std::size_t defaultSpan = 0;
    };

    struct ArgumentDistribution {
        enum Result { None, Unique, Ambiguous } result = None;
        std::vector<std::size_t> slots;
        std::size_t conflict = 0;
    };

    // A row represents arriving at a parameter, and a pack has a second
    // row for continuing a run already started. Counts saturate at two.
    template<typename Accept>
    inline ArgumentDistribution distributePrefix(const std::vector<ArgumentSlot>& slots, std::size_t count, const std::vector<bool>& defaults, Accept accepts) {
        struct State {
            std::uint8_t ways = 0;
            std::size_t conflict = 0;
            std::size_t taken = 0;
        };
        std::vector rows(slots.size() + 1, std::vector<State>(count + 1));
        rows.back()[count].ways = 1;
        for (std::size_t i = slots.size(); i-- > 0;) {
            const auto& slot = slots[i];
            auto& row = rows[i];
            const auto& next = rows[i + 1];
            row[count] = ((slot.pack && slot.length.value_or(0) == 0) || slot.optional) ? next[count] : State{};
            row[count].taken = 0;
            std::vector<State> continued(slot.pack && !slot.length ? count + 1 : 0);
            if (!continued.empty()) continued[count] = row[count];
            if (slot.defaultSpan) row[count] = {rows[i + slot.defaultSpan][count].ways,
                rows[i + slot.defaultSpan][count].conflict, 0};
            for (std::size_t j = count; j-- > 0;) {
                if (slot.defaultSpan && defaults[j]) {
                    const auto tail = rows[i + slot.defaultSpan][j + 1];
                    row[j] = {tail.ways, tail.conflict, 1};
                    continue;
                }
                if (slot.pack && !slot.length) {
                    const auto stop = next[j];
                    auto take = [&](bool started) {
                        if (!accepts(i, j, 0, started)) return State{};
                        if (!started && defaults[j]) {
                            auto value = next[j + 1];
                            value.taken = 1;
                            return value;
                        }
                        auto value = continued[j + 1];
                        ++value.taken;
                        return value;
                    };
                    const auto compose = [&](State taken) {
                        if (!stop.ways) return taken;
                        if (taken.ways) return State{2, j, 0};
                        return State{stop.ways, stop.conflict, 0};
                    };
                    continued[j] = compose(take(true));
                    row[j] = compose(take(false));
                }
                else if (slot.pack && defaults[j] && accepts(i, j, 0, false)) {
                    row[j] = {next[j + 1].ways, next[j + 1].conflict, 1};
                }
                else {
                    const auto size = slot.pack ? *slot.length : 1;
                    if (size > count - j || !next[j + size].ways) continue;
                    bool compatible = true;
                    for (std::size_t k = 0; k < size; ++k) compatible &= accepts(i, j + k, k, k != 0);
                    if (compatible) row[j] = {next[j + size].ways, next[j + size].conflict, size};
                }
            }
        }
        const auto decision = rows.front().front();
        if (!decision.ways) {
            // Find the first argument after the longest viable prefix.
            std::size_t reached = 0;
            for (std::size_t i = 0; i < slots.size() && reached < count; ++i) {
                const auto& slot = slots[i];
                const auto limit = slot.pack ? slot.length.value_or(count - reached) : 1;
                for (std::size_t n = 0; n < limit && reached < count && accepts(i, reached, n, n != 0); ++n)
                    ++reached;
            }
            return {ArgumentDistribution::None, {}, std::min(reached, count ? count - 1 : 0)};
        }
        if (decision.ways > 1) return {ArgumentDistribution::Ambiguous, {}, decision.conflict};
        ArgumentDistribution result{ArgumentDistribution::Unique};
        for (std::size_t i = 0, j = 0; i < slots.size();) {
            const auto& choice = rows[i][j];
            const auto defaultSpan = slots[i].defaultSpan;
            result.slots.insert(result.slots.end(), choice.taken, i);
            i += defaultSpan && (j == count || defaults[j]) ? defaultSpan : 1;
            j += choice.taken;
        }
        return result;
    }
}