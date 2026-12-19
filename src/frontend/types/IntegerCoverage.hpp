#pragma once

#include <cstdint>
#include <map>

namespace AOO::Frontend {
    struct IntegerCoverage {
        std::map<std::uint64_t, std::uint64_t> intervals;

        inline bool covers(std::uint64_t first, std::uint64_t last) const {
            auto it = intervals.upper_bound(first);
            if (it == intervals.begin()) return false;
            return (--it)->second >= last;
        }

        inline bool insert(std::uint64_t first, std::uint64_t last) {
            if (first > last || covers(first, last)) return false;
            auto it = intervals.lower_bound(first);
            if (it != intervals.begin()) {
                auto prev = it;
                --prev;
                if (prev->second >= first - 1) {
                    first = prev->first;
                    it = intervals.erase(prev);
                }
            }
            while (it != intervals.end() && (it->first <= last || it->first - last == 1)) {
                if (it->second > last) last = it->second;
                it = intervals.erase(it);
            }
            intervals.emplace(first, last);
            return true;
        }
    };
} // namespace AOO::Frontend