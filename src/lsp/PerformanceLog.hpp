#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <format>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#ifdef _WIN32
    #include <process.h>
#else
    #include <unistd.h>
#endif

namespace AOO::LSP {
    struct PerformanceLog {
        enum Level { Off, Error, Info, Verbose };
        using Clock = std::chrono::steady_clock;

        std::atomic<Level> level{Off};

        inline void configure(std::string_view value) {
            level = value == "verbose" ? Verbose : value == "info" ? Info : value == "error" ? Error : Off;
        }

        inline bool enabled(Level minimum) const { return level.load(std::memory_order_relaxed) >= minimum; }

        static inline auto milliseconds(Clock::duration elapsed) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
        }

        static inline auto pid() {
#ifdef _WIN32
            return _getpid();
#else
            return getpid();
#endif
        }

        static inline void write(std::string_view label, std::string message) {
            for (auto& ch : message)
                if (ch == '\n' || ch == '\r') ch = ' ';
            const auto stamp = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
            const auto line = std::format("[{:%FT%TZ}] [{}] {}\n", stamp, label, message);
            std::fwrite(line.data(), 1, line.size(), stderr);
            std::fflush(stderr);
        }
    };

    struct AnalysisLog {
        using Clock = PerformanceLog::Clock;

        const PerformanceLog& log;
        const std::size_t id;
        const Clock::time_point started = Clock::now();

        inline AnalysisLog(const PerformanceLog& log, std::size_t id, std::function<std::size_t()> pending)
            : log(log), id(id), watcher([this, pending = std::move(pending)] { watch(pending); }) {}

        inline ~AnalysisLog() {
            {
                std::lock_guard lock(mutex);
                finished = true;
            }
            changed.notify_one();
        }

        inline void stage(const char* name) {
            const auto now = Clock::now();
            const char* previous;
            Clock::duration elapsed;
            {
                std::lock_guard lock(mutex);
                previous = current;
                elapsed = now - stageStarted;
                current = name;
                stageStarted = now;
            }
            if (previous && log.enabled(PerformanceLog::Verbose))
                log.write("verbose", std::format("Analysis #{} phase={} duration={} ms", id, previous, log.milliseconds(elapsed)));
        }

    private:
        std::mutex mutex;
        std::condition_variable changed;
        const char* current = nullptr;
        Clock::time_point stageStarted = started;
        bool finished = false;
        std::jthread watcher;

        inline void watch(const std::function<std::size_t()>& pending) {
            using namespace std::chrono_literals;
            std::unique_lock lock(mutex);
            auto next = started + 3s;
            while (!changed.wait_until(lock, next, [this] { return finished; })) {
                const auto phase = current;
                lock.unlock();
                log.write("warning", std::format("Analysis #{} still running phase={} elapsed={} ms pending={}",
                    id, phase ? phase : "finishing", log.milliseconds(Clock::now() - started), pending()));
                next = Clock::now() + 5s;
                lock.lock();
            }
        }
    };
} // namespace AOO::LSP