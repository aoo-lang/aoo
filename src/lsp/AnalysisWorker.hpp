#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>

#include <llvm/Support/thread.h>
#ifdef _WIN32
    #include <llvm/Support/COM.h>
#endif

#include "Diagnostics.hpp"
#include "CursorQuery.hpp"
#include "ProjectQueries.hpp"

namespace AOO::LSP {
    struct AnalysisJob {
        std::shared_ptr<const Program> program;
        std::shared_ptr<const WorkspaceInputs> inputs;
        std::vector<std::string> documents;
        std::size_t revision;
        std::string trigger, reason;
        bool markdown;

        // A current job owes diagnostics. A retired job remains wanted
        // until its last consumer receives a snapshot or is cancelled.
        std::atomic<bool> wanted{true};
        // Accessed only by the scheduler while holding its queue lock.
        int priority = 2;
        PerformanceLog::Clock::time_point queued;
        // Only the server attaches and detaches request consumers.
        std::set<std::string> waiters;
        bool current = true, partialTokens = false;
        std::shared_ptr<const NavigationMap> available;
        Boot::Stage stage = Boot::Stage::Names;
        std::size_t analysisID = 0;
        // Accessed only by the server thread after receiving the job.
        std::optional<Analysis> result;
    };

    // The job identifies the program, revision and frozen document versions.
    // Only the final notification transfers access to job->result.
    struct AnalysisCompletion {
        std::shared_ptr<AnalysisJob> job;
        Boot::Stage stage;
        std::shared_ptr<const NavigationMap> navigation;
        std::size_t id;
        PerformanceLog::Clock::time_point started;
    };

    struct CollectInputsJob {
        std::filesystem::path root;
        std::shared_ptr<const WorkspaceInputs> workspace;
        std::vector<std::shared_ptr<const Program>> programs;
        std::atomic<bool> wanted{true};
        std::vector<std::shared_ptr<const Program>> collected;
        std::vector<std::string> errors;
    };

    struct CursorJob {
        std::shared_ptr<const Program> program;
        std::shared_ptr<const WorkspaceInputs> inputs;
        std::string uri;
        json::Object position;
        CursorQueryKind kind;
        bool snippets, markdown;
        bool labelDetails = false;
        std::string trigger;
        std::atomic<bool> wanted{true};
        CursorResult result;
        std::optional<ProjectRequest> project;
        std::string projectError;
    };

    class AnalysisWorker {
        using Job = std::shared_ptr<AnalysisJob>;
        using Collection = std::shared_ptr<CollectInputsJob>;
        using Clock = PerformanceLog::Clock;

    public:
        inline AnalysisWorker(const std::filesystem::path& executable, const PerformanceLog& log,
            std::function<void(AnalysisCompletion)> completed, std::function<void(Collection)> collected,
            std::function<void(std::shared_ptr<CursorJob>)> cursorCompleted, std::function<std::size_t()> pending)
            : executable(executable), log(log), completed(std::move(completed)), collected(std::move(collected)), pending(std::move(pending)),
              cursorCompleted(std::move(cursorCompleted)), headers([&log](const Boot::HeaderCache::Metric& metric) {
                  if (log.enabled(PerformanceLog::Verbose))
                      log.write("verbose", std::format("C headers cache={} entries={} estimatedBytes={} evictions={} discovery={} ms validation={} ms parse={} ms",
                          metric.result, metric.entries, metric.bytes, metric.evictions, log.milliseconds(metric.discovery),
                          log.milliseconds(metric.validation), log.milliseconds(metric.parse)));
              }),
              thread(std::optional<unsigned>{Frontend::InstantiationLimits::stackSize}, [this] { run(); }),
              cursorThread(std::optional<unsigned>{Frontend::InstantiationLimits::stackSize}, [this] { runCursor(); }) {}

        inline ~AnalysisWorker() {
            {
                std::lock_guard lock(mutex);
                stopping = true;
            }
            changed.notify_one();
            cursorChanged.notify_one();
            thread.join();
            cursorThread.join();
        }

        inline void submit(const Job& job, int priority) {
            {
                std::lock_guard lock(mutex);
                job->priority = priority;
                job->queued = Clock::now();
                jobs.push_back(job);
            }
            changed.notify_one();
        }

        inline void promote(const Job& job, int priority) {
            std::lock_guard lock(mutex);
            job->priority = std::min(job->priority, priority);
        }

        inline void submit(Collection job) {
            {
                std::lock_guard lock(mutex);
                collection = std::move(job);
            }
            changed.notify_one();
        }

        inline void submit(std::shared_ptr<CursorJob> job) {
            {
                std::lock_guard lock(mutex);
                if (job->project) {
                    std::erase_if(projects, [](const auto& entry) { return !entry->wanted.load(std::memory_order_relaxed); });
                    projects.push_back(std::move(job));
                } else cursors[static_cast<std::size_t>(job->kind)] = std::move(job);
            }
            cursorChanged.notify_one();
        }

    private:
        const std::filesystem::path& executable;
        const PerformanceLog& log;
        const std::function<void(AnalysisCompletion)> completed;
        const std::function<void(Collection)> collected;
        const std::function<std::size_t()> pending;
        const std::function<void(std::shared_ptr<CursorJob>)> cursorCompleted;
        Boot::HeaderCache headers;
        std::mutex mutex;
        std::condition_variable changed;
        std::condition_variable cursorChanged;
        std::deque<Job> jobs;
        Collection collection;
        std::array<std::shared_ptr<CursorJob>, 4> cursors;
        std::deque<std::shared_ptr<CursorJob>> projects;
        bool stopping = false;
        std::size_t nextAnalysis = 0;
        llvm::thread thread;
        llvm::thread cursorThread;

        inline void runCursor() {
            const char marker = 0;
            Frontend::InstantiationLimits::stackStart = reinterpret_cast<std::uintptr_t>(&marker);
#ifdef _WIN32
            llvm::sys::InitializeCOMRAII com(llvm::sys::COMThreadingMode::SingleThreaded);
#endif
            for (;;) {
                std::shared_ptr<CursorJob> job;
                {
                    std::unique_lock lock(mutex);
                    const auto next = [&] { return std::ranges::find_if(cursors, [](const auto& job) { return bool(job); }); };
                    cursorChanged.wait(lock, [&] { return stopping || next() != cursors.end() || !projects.empty(); });
                    if (stopping) return;
                    if (const auto at = next(); at != cursors.end()) job = std::exchange(*at, {});
                    else {
                        job = std::move(projects.front());
                        projects.pop_front();
                    }
                }
                try {
                    const auto check = [&] { if (!job->wanted.load(std::memory_order_relaxed)) throw AnalysisObsolete{}; };
                    check();
                    if (job->project) {
                        auto reply = projectQuery(*job->project, *job->inputs, job->uri, executable, headers, check);
                        job->result.value = std::move(reply.value);
                        job->projectError = std::move(reply.error);
                    } else {
                        job->result = analyzeCursor(*job->program, *job->inputs, job->uri, &job->position,
                            job->kind, job->snippets, job->markdown, job->labelDetails, job->trigger, executable, headers, check);
                    }
                    check();
                } catch (const AnalysisObsolete&) {
                    continue;
                } catch (const std::exception& issue) {
                    if (job->project) job->projectError = "The project could not be analyzed safely.";
                    if (log.enabled(PerformanceLog::Error))
                        log.write("error", std::format("Cursor analysis failed: {}", issue.what()));
                }
                cursorCompleted(std::move(job));
            }
        }

        inline void collect(Collection job) {
            auto check = [&] { if (!job->wanted) throw AnalysisObsolete{}; };
            try {
                for (const auto& program : job->programs) {
                    check();
                    try {
                        auto input = program->collect(job->root, job->workspace->edits, check);
                        if (log.enabled(PerformanceLog::Verbose))
                            log.write("verbose", std::format("Program inputs collected directories={} identities={} sources={}",
                                input->input->paths.directoryScans, input->input->identities.size(), input->input->paths.files.size()));
                        job->collected.push_back(std::move(input));
                    } catch (const std::exception& error) {
                        auto input = std::make_shared<Program>(*program);
                        input->input = std::make_shared<ProgramInputs>();
                        job->collected.push_back(std::move(input));
                        job->errors.push_back(error.what());
                    }
                }
                check();
            } catch (const AnalysisObsolete&) {
                return;
            }
            collected(std::move(job));
        }

        inline void run() {
            const char marker = 0;
            Frontend::InstantiationLimits::stackStart = reinterpret_cast<std::uintptr_t>(&marker);
#ifdef _WIN32
            llvm::sys::InitializeCOMRAII com(llvm::sys::COMThreadingMode::SingleThreaded);
#endif
            for (;;) {
                Job job;
                {
                    std::unique_lock lock(mutex);
                    changed.wait(lock, [this] { return stopping || collection || !jobs.empty(); });
                    if (stopping) return;
                    if (collection) {
                        auto work = std::move(collection);
                        lock.unlock();
                        collect(std::move(work));
                        continue;
                    }
                    std::erase_if(jobs, [](const Job& candidate) { return !candidate->wanted; });
                    if (jobs.empty()) continue;
                    const auto now = Clock::now();
                    const auto best = std::ranges::min_element(jobs, {}, [&](const Job& candidate) {
                        // An eligible background job eventually gets a turn.
                        return now - candidate->queued >= std::chrono::seconds(2) ? -1 : candidate->priority;
                    });
                    job = std::move(*best);
                    jobs.erase(best);
                }
                if (!job->wanted) continue;
                const auto started = Clock::now();
                const auto id = ++nextAnalysis;
                auto obsolete = [&] { return !job->wanted.load(std::memory_order_relaxed); };
                try {
                    std::optional<AnalysisLog> task;
                    if (log.enabled(PerformanceLog::Info)) {
                        task.emplace(log, id, pending);
                        log.write("info", std::format("Analysis #{} started trigger={} reason={} revision={} file={}",
                            task->id, job->trigger, job->reason, job->revision, job->documents.front()));
                    }
                    try {
                        job->result = analyze(*job->program, *job->inputs, job->documents, executable, job->markdown, headers,
                            task ? &*task : nullptr, obsolete, [&](Boot::Stage stage, std::shared_ptr<const NavigationMap> navigation) {
                                completed({job, stage, std::move(navigation), id, started});
                            });
                    } catch (const AnalysisObsolete& stop) {
                        if (task) log.write("info", std::format("Analysis #{} abandoned revision={} phase={}",
                            task->id, job->revision, stop.phase ? stop.phase : "source files"));
                        continue;
                    }
                    if (task) log.write("info", std::format("Analysis #{} finished programs=1 files={} duration={} ms",
                        task->id, job->result->files, log.milliseconds(Clock::now() - task->started)));
                    if (log.enabled(PerformanceLog::Verbose))
                        log.write("verbose", std::format("Analysis inputs directories={} identities={}",
                            job->result->directoryScans, job->result->identities));
                } catch (const std::exception& error) {
                    job->result.emplace();
                    job->result->inputs.incomplete = true;
                    job->result->error = "AOO analysis failed for " + job->documents.front() + " (" + error.what() + ")";
                }
                completed({std::move(job), Boot::Stage::MIR, {}, id, started});
            }
        }
    };
} // namespace AOO::LSP