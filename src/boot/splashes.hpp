#pragma once

#include <iterator>
#include <random>
#include <string_view>

namespace AOO::Boot {
    inline constexpr std::string_view splashes[] = {
        "Warning: Binary is too round. Attempting to compress fluff.",
        "Concurrency error: Another process detected in file territory. Initiating hiss.",
        "Flattening ears... hiding from the predator bugs (there may be some).",
        "Stamina depleted. Execution paused for a 14-hour nap.",
        "Optimization standing-on-tail-to-prevent-reference-freeze applied.",
        "Deploying ambush protocol. Waiting for valid syntax to pass by.",
        "Fatal Error: User attempted to pet the compiler!",
        "Round pupils are searching for imported modules.",
        "Compiling... Please maintain a minimum distance of 500 meters.",
        "Leave a frozen pika at the app entrance. Do NOT knock."
    };

    inline std::string_view randomSplash() {
        return splashes[std::random_device{}() % std::size(splashes)];
    }
} // namespace AOO::Boot